#include "ecg_signal.h"

#include <string.h>

#include "ecg_filter_coeff.h"

/*
 * All stages here are power-of-two leaky integrators and boxcar moving averages.
 *
 * Why not the biquads that gen_ecg_filters.py originally designed: a Q14
 * direct-form-I biquad with a rounding term on the accumulator is biased, and a
 * high-pass section's denominator at z=1 is deliberately near zero. Measured on
 * a constant input, a 5 Hz Q14 high-pass amplified that constant rounding bias
 * by 16384/16 = 1024x and settled at a steady 339-count output instead of zero,
 * which the energy stage then turned into a permanent stream of false beats on a
 * dead-flat electrode. Cascaded boxcars and shift-based integrators have no
 * recursion to amplify a bias, their DC nulls are exact by construction, and
 * their arithmetic is identical under ARMCC and under the host compiler, so a
 * synthetic-beat pass is a statement about the shipping firmware.
 */

/* --------------------------------------------------------- integer helpers */

/* Truncation toward zero, which C99 defines for every sign. Shifting a negative
 * signed value is only implementation-defined, and these modules are compiled by
 * two different compilers. */
static int32_t idiv_pow2(int32_t v, uint8_t k)
{
    return v / (int32_t)(1L << k);
}

static int32_t clamp_i16(int32_t v)
{
    if (v > 32767) { return 32767; }
    if (v < -32768) { return -32768; }
    return v;
}

/* ------------------------------------------------------------ boxcar stage */

typedef struct {
    int32_t ring[ECG_BOX_MAX_TAPS];
    int32_t sum;
    uint16_t head;
    uint16_t fill;
    uint16_t taps;
    uint8_t  shift;      /* log2(taps) when taps is a power of two, else unused */
    uint8_t  use_div;    /* 1 -> divide by taps (for the 50/60 Hz comb) */
} boxcar_t;

static void box_init(boxcar_t *b, uint16_t taps, uint8_t shift, uint8_t use_div)
{
    memset(b, 0, sizeof(*b));
    b->taps = taps;
    b->shift = shift;
    b->use_div = use_div;
}

static int32_t box_run(boxcar_t *b, int32_t x)
{
    int32_t avg;

    if (b->fill == 0U) {
        b->sum = 0;
    }
    if (b->fill < b->taps) {
        b->fill++;
    } else {
        b->sum -= b->ring[b->head];   /* drop the sample about to be overwritten */
    }
    b->ring[b->head] = x;
    b->sum += x;
    b->head = (uint16_t)((b->head + 1U) % b->taps);

    if (b->use_div != 0U) {
        avg = b->sum / (int32_t)b->fill;   /* exact comb while still filling */
    } else {
        avg = idiv_pow2(b->sum, b->shift);
    }
    return clamp_i16(avg);
}

/* --------------------------------------------------------------- filter state */

/* display path: baseline estimate, then the mains comb */
static int32_t s_base1;
static int32_t s_base2;
static boxcar_t s_comb;

/* Display-only baseline tracker (faster than s_base1/2, see
 * ECG_DISPLAY_BASELINE_SHIFT_K): removes respiration/motion drift from the OLED
 * trace without altering the detector's baseline/QRS branch. */
static int32_t s_dbase1;
static int32_t s_dbase2;

/* QRS path: a second, much faster baseline removal giving the ~5 Hz high-pass,
 * then a single 20-tap boxcar that both smooths and nulls 50 Hz. */
static int32_t s_qbase;
static int32_t s_qbase2;
static boxcar_t s_lp_qrs;


/* moving-window integrator over the squared derivative */
static uint16_t s_mwi_ring[ECG_MWI_WINDOW_SAMPLES];
static uint32_t s_mwi_head;
static uint32_t s_mwi_fill;
static int64_t  s_mwi_sum;

/* Adaptive QRS detector (PT-lite): a noise-peak estimate and a signal-peak
 * estimate, both tracked in Q8 fixed point, give a threshold that follows the
 * signal's own amplitude:
 *
 *     threshold = NPK + ECG_THRESH_RATIO_PERCENT * (SPK - NPK)
 *
 * The old single-floor design could not see a small QRS: the floor sat a few
 * counts under the beat peak, so the excess above it was 0 and the jitter guard
 * (16) hid everything. The two-peak estimator needs no absolute count value --
 * the analog front-end gain is unverified -- and a search-back pass bridges a
 * quiet stretch longer than 1.66 x the running mean RR instead of dropping into a
 * multi-second gap. */
static uint32_t s_spk_fp;      /* signal peak estimate, Q8 energy units */
static uint32_t s_npk_fp;      /* noise  peak estimate, Q8 energy units */
static uint32_t s_cal_max;     /* largest energy seen in the calibration window */
static uint32_t s_peak_track_left; /* samples left to record the current beat's peak */
static uint32_t s_peak_val;
static uint32_t s_since_beat;  /* samples since the last accepted/recovered beat */
static uint32_t s_rr_avg;      /* running mean RR, samples */
static uint32_t s_cand_peak;   /* largest post-refractory energy since the beat */
static uint32_t s_cand_age;
static uint32_t s_prev_e;
static uint32_t s_prev2_e;
static bool     s_pt_ready;
static bool     s_have_prev_beat;
static uint32_t s_beat_count;
static uint32_t s_sample_index;
/* Detector-relative age, in samples since the last detector reset. Kept separate
 * from s_sample_index so ecg_signal_reset_detection() can restart the settling
 * and calibration windows without rewinding the RAW time axis. */
static uint32_t s_detect_age;
static ecg_notch_t s_notch_mode = ECG_NOTCH_DEFAULT;

/* signal quality, bucketed so the window slides without a 1000-entry ring */
#define QUALITY_BUCKETS         20U
#define QUALITY_BUCKET_SAMPLES  50U
static int16_t  s_q_min[QUALITY_BUCKETS];
static int16_t  s_q_max[QUALITY_BUCKETS];
static uint8_t  s_q_bucket;
static uint8_t  s_q_in_bucket;
static bool     s_q_filled;
static uint16_t s_rail_streak;
static bool     s_saturated;

static void apply_notch_config(void)
{
    switch (s_notch_mode) {
    case ECG_NOTCH_60HZ:
        box_init(&s_comb, ECG_COMB_TAPS_60HZ, 0U, 1U);
        break;
    case ECG_NOTCH_OFF:
        box_init(&s_comb, 1U, 0U, 1U);   /* unity passthrough, same code path */
        break;
    case ECG_NOTCH_50HZ:
    default:
        box_init(&s_comb, ECG_COMB_TAPS_50HZ, 0U, 1U);
        break;
    }
}

/* Filter and detector state, everything except the monotonic sample counter.
 * Split out of ecg_signal_reset() so a lead detach/re-attach can clear the
 * conditioning and re-run settling/calibration without rewinding the RAW time
 * axis (see ecg_signal_reset_detection()). */
static void reset_detector_state(void)
{
    s_base1 = 0;
    s_base2 = 0;
    s_dbase1 = 0;
    s_dbase2 = 0;
    s_qbase = 0;
    s_qbase2 = 0;
    apply_notch_config();
    box_init(&s_lp_qrs, ECG_QRS_LP_TAPS, 0U, 1U);

    memset(s_mwi_ring, 0, sizeof(s_mwi_ring));
    s_mwi_head = 0U;
    s_mwi_fill = 0U;
    s_mwi_sum = 0;

    /* Detector state: everything the decision needs is re-learned after a
     * reset, so a lead re-attach re-runs settling + calibration. */
    s_beat_count = 0U;
    s_detect_age = 0U;
    s_spk_fp = 0U;
    s_npk_fp = 0U;
    s_cal_max = 0U;
    s_peak_track_left = 0U;
    s_peak_val = 0U;
    s_since_beat = 0U;
    s_rr_avg = 0U;
    s_cand_peak = 0U;
    s_cand_age = 0U;
    s_prev_e = 0U;
    s_prev2_e = 0U;
    s_pt_ready = false;
    s_have_prev_beat = false;

    for (uint8_t i = 0U; i < QUALITY_BUCKETS; i++) {
        s_q_min[i] = INT16_MAX;
        s_q_max[i] = INT16_MIN;
    }
    s_q_bucket = 0U;
    s_q_in_bucket = 0U;
    s_q_filled = false;
    s_rail_streak = 0U;
    s_saturated = false;
}

void ecg_signal_reset(void)
{
    reset_detector_state();
    s_sample_index = 0U;
}

void ecg_signal_reset_detection(void)
{
    /* Clear filters, detector and quality history but keep s_sample_index: the
     * serial sample axis must not jump back to zero when a lead drops out and
     * comes back. */
    reset_detector_state();
}

void ecg_signal_set_notch(ecg_notch_t notch)
{
    if (notch != s_notch_mode) {
        s_notch_mode = notch;
        apply_notch_config();
    }
}

ecg_notch_t ecg_signal_get_notch(void)
{
    return s_notch_mode;
}

/* ------------------------------------------------------------- the stages */

/* Two cascaded leaky integrators at 2^8 samples give ~0.62 Hz per pole, which
 * removes wander without eating a QRS complex. */
static int32_t remove_display_baseline(int32_t x)
{
    int32_t scaled = x * (int32_t)(1L << ECG_BASELINE_INPUT_Q);

    s_dbase1 += idiv_pow2(scaled - s_dbase1, ECG_DISPLAY_BASELINE_SHIFT_K);
    s_dbase2 += idiv_pow2(s_dbase1 - s_dbase2, ECG_DISPLAY_BASELINE_SHIFT_K);
    return x - idiv_pow2(s_dbase2, ECG_BASELINE_INPUT_Q);
}

static int32_t remove_baseline(int32_t x)
{
    /* x is a 12-bit ADC code widened through uint16_t, so it is non-negative and
     * at most 65535; scaling by 2^Q as a multiplication keeps that defined the
     * same way on both compilers instead of leaning on a signed shift. */
    int32_t scaled = x * (int32_t)(1L << ECG_BASELINE_INPUT_Q);

    s_base1 += idiv_pow2(scaled - s_base1, ECG_BASELINE_SHIFT_K);
    s_base2 += idiv_pow2(s_base1 - s_base2, ECG_BASELINE_SHIFT_K);
    return x - idiv_pow2(s_base2, ECG_BASELINE_INPUT_Q);
}

/* The QRS high-pass is the same construction with a much shorter time constant:
 * fc = FS / (2*pi*2^ECG_QRS_HP_SHIFT) ~= 5 Hz. */
static int32_t qrs_highpass(int32_t x)
{
    /* Two cascaded 5 Hz leaky high-pass poles: a single pole lets low-frequency
     * baseline wander through, and squaring that residue produces an energy
     * floor as large as the QRS itself. */
    s_qbase += idiv_pow2(x - s_qbase, ECG_QRS_HP_SHIFT);
    x = x - s_qbase;
    s_qbase2 += idiv_pow2(x - s_qbase2, ECG_QRS_HP_SHIFT);
    return x - s_qbase2;
}

static uint32_t integrate_qrs(int32_t bandlimited)
{
    int32_t d;
    int64_t sq;
    uint16_t e;
    int64_t avg;

    /* Squared QRS-band envelope. A 3-point derivative used to feed this stage,
     * but it amplified broadband noise as much as the QRS; the band-limited
     * sample itself is a far cleaner feature once the 5 Hz high-pass is two
     * poles. The square is clamped to uint16 here so the moving window sum
     * cannot overflow. */
    d = bandlimited;
    if (d < 0) {
        d = -d;
    }
    sq = ((int64_t)d * d) >> ECG_SQUARE_SHIFT;
    if (sq < 0) {
        sq = 0;
    }
    if (sq > 0xFFFF) {
        sq = 0xFFFF;    /* only reachable on a wildly over-ranged front-end */
    }
    e = (uint16_t)sq;

    s_mwi_sum -= s_mwi_ring[s_mwi_head];
    s_mwi_ring[s_mwi_head] = e;
    s_mwi_sum += e;
    s_mwi_head = (uint32_t)((s_mwi_head + 1U) % ECG_MWI_WINDOW_SAMPLES);
    if (s_mwi_fill < ECG_MWI_WINDOW_SAMPLES) {
        s_mwi_fill++;
    }

    avg = s_mwi_sum / (int64_t)s_mwi_fill;
    return (avg < 0) ? 0U : (uint32_t)avg;
}

/*
 * Self-scaling detection: compare the current excess over the long-term energy
 * floor with a fraction of the largest such excess seen recently. The envelope
 * rises instantly and decays with a fixed time constant, so the threshold
 * follows a patient's actual signal amplitude instead of a hard-coded number -
 * which matters because front-end gain is UNVERIFIED and could be anything.
 */
/*
 * Returns 1 when a beat fires at this sample, 0 otherwise, or -delay when the
 * search-back pass recovers a beat <delay> samples ago (so the caller can stamp
 * the RR with the real beat position).
 */
static int32_t detect_qrs(uint32_t energy)
{
    uint32_t thr_fp;
    uint32_t e_fp;
    uint32_t diff;

    if (s_detect_age < ECG_SETTLE_SAMPLES) {
        s_prev2_e = s_prev_e;
        s_prev_e = energy;
        return 0;
    }
    if (s_detect_age < ECG_SETTLE_SAMPLES + ECG_CALIBRATE_SAMPLES) {
        if (energy > s_cal_max) {
            s_cal_max = energy;
        }
        s_prev2_e = s_prev_e;
        s_prev_e = energy;
        return 0;
    }
    if (!s_pt_ready) {
        s_pt_ready = true;
        s_spk_fp = s_cal_max << 8;
        s_npk_fp = (((s_cal_max * ECG_NPK_SEED_PERCENT) / 100U) + 1U) << 8;
        s_since_beat = 0U;
        s_rr_avg = 0U;
        s_cand_peak = 0U;
        s_cand_age = 0U;
        s_peak_track_left = 0U;
        s_peak_val = 0U;
        s_have_prev_beat = false;
    }

    if (s_peak_track_left > 0U) {
        if (energy > s_peak_val) {
            s_peak_val = energy;
        }
        s_peak_track_left--;
        if (s_peak_track_left == 0U) {
            int32_t tgt = (int32_t)s_peak_val << 8;
            s_spk_fp = (uint32_t)((int32_t)s_spk_fp + (tgt - (int32_t)s_spk_fp) / (int32_t)ECG_PEAK_TRACK_DIV);
        }
    }

    thr_fp = s_npk_fp;
    if (s_spk_fp > s_npk_fp) {
        thr_fp += ((s_spk_fp - s_npk_fp) * ECG_THRESH_RATIO_PERCENT) / 100U;
    }

    s_since_beat++;

    if (s_since_beat > ECG_REFRACTORY_SAMPLES) {
        if (energy > s_cand_peak) {
            s_cand_peak = energy;
            s_cand_age = s_since_beat;
        }
    }

    e_fp = energy << 8;
    /* Fire on the rising edge only. When the refractory window ends while the
     * integrator is still decaying from the previous QRS (broad/tall-T
     * morphology), the old test fired on that tail and produced a phantom beat
     * ~181 ms after the real R, which then sat below ECG_RR_MIN_SAMPLES and
     * reset the RR history forever (HR stuck in ACQUIRING). Requiring the
     * energy to be rising skips the decaying tail and still fires within one
     * sample of a genuine next QRS, including 300 bpm (RR 200 ms). */
    if ((s_since_beat > ECG_REFRACTORY_SAMPLES) && (e_fp > thr_fp) && (energy > s_prev_e)) {
        if (s_have_prev_beat && (s_rr_avg > 0U)) {
            s_rr_avg = (uint32_t)((int32_t)s_rr_avg + ((int32_t)s_since_beat - (int32_t)s_rr_avg) / (int32_t)ECG_PEAK_TRACK_DIV);
        } else if (s_have_prev_beat) {
            s_rr_avg = s_since_beat;
        } else {
            s_have_prev_beat = true;
        }
        s_since_beat = 0U;
        s_cand_peak = 0U;
        s_cand_age = 0U;
        s_peak_track_left = ECG_PEAK_TRACK_SAMPLES;
        s_peak_val = energy;
        s_prev2_e = s_prev_e;
        s_prev_e = energy;
        return 1;
    }

    if ((s_prev_e >= s_prev2_e) && (s_prev_e > energy)
        && ((s_prev_e << 8) <= thr_fp) && (s_since_beat > ECG_NPK_UPDATE_AFTER_SAMPLES)) {
        int32_t tgt = (int32_t)s_prev_e << 8;
        s_npk_fp = (uint32_t)((int32_t)s_npk_fp + (tgt - (int32_t)s_npk_fp) / (int32_t)ECG_PEAK_TRACK_DIV);
    }

    /* SPK decay / lock-out escape. A single big artefact accepted as a beat can
     * leave SPK far above the real QRS energy; because SPK only updates when a
     * beat fires, the threshold (= NPK + 50% of SPK) then sits above every real
     * beat, no beat fires, and the detector is locked out for good. Every
     * couple of seconds without a beat, SPK is pulled a quarter of the way
     * down toward NPK, with a floor at NPK + 3 energy units, so the escape is
     * bounded and the threshold tracks back down to the real signal. */
    if (s_since_beat > 0U && (s_since_beat % ECG_SPK_DECAY_PERIOD_SAMPLES) == 0U) {
        uint32_t span = (s_spk_fp > s_npk_fp) ? (s_spk_fp - s_npk_fp) : 0U;
        uint32_t floor_fp = s_npk_fp + ((uint32_t)ECG_SPK_FLOOR_ENERGY << 8);
        s_spk_fp -= span / 4U;
        if (s_spk_fp < floor_fp) {
            s_spk_fp = floor_fp;
        }
    }

    if (s_have_prev_beat && (s_rr_avg > 0U) && (s_cand_peak > 0U)) {
        uint32_t limit = (s_rr_avg * ECG_SEARCHBACK_RR_PERCENT) / 100U;
        if (limit < 360U) {
            limit = 360U;
        }
        if (s_since_beat > limit) {
            diff = (s_spk_fp > s_npk_fp) ? (s_spk_fp - s_npk_fp) : 0U;
            if ((s_cand_peak << 8) > (s_npk_fp + (diff * ECG_SEARCHBACK_RATIO_PERCENT) / 100U)) {
                uint32_t delay = s_since_beat - s_cand_age;
                int32_t tgt = (int32_t)s_cand_peak << 8;
                s_spk_fp = (uint32_t)((int32_t)s_spk_fp + (tgt - (int32_t)s_spk_fp) / (int32_t)ECG_PEAK_TRACK_DIV);
                s_rr_avg = (uint32_t)((int32_t)s_rr_avg + ((int32_t)s_cand_age - (int32_t)s_rr_avg) / (int32_t)ECG_PEAK_TRACK_DIV);
                s_since_beat = delay;
                s_cand_peak = 0U;
                s_cand_age = 0U;
                s_prev2_e = s_prev_e;
                s_prev_e = energy;
                return -(int32_t)delay;
            }
        }
    }

    s_prev2_e = s_prev_e;
    s_prev_e = energy;
    return 0;
}

static void update_quality(int16_t display)
{
    if (s_q_in_bucket == 0U) {
        s_q_min[s_q_bucket] = display;
        s_q_max[s_q_bucket] = display;
    } else {
        if (display < s_q_min[s_q_bucket]) { s_q_min[s_q_bucket] = display; }
        if (display > s_q_max[s_q_bucket]) { s_q_max[s_q_bucket] = display; }
    }
    if (++s_q_in_bucket >= QUALITY_BUCKET_SAMPLES) {
        s_q_in_bucket = 0U;
        s_q_bucket = (uint8_t)((s_q_bucket + 1U) % QUALITY_BUCKETS);
        if (s_q_bucket == 0U) {
            s_q_filled = true;
        }
    }
}

uint16_t ecg_signal_peak_to_peak(void)
{
    int16_t lo = INT16_MAX;
    int16_t hi = INT16_MIN;
    uint8_t limit = s_q_filled ? QUALITY_BUCKETS : s_q_bucket;
    uint8_t i;

    if (limit == 0U) {
        return 0U;
    }
    for (i = 0U; i < limit; i++) {
        if (s_q_min[i] < lo) { lo = s_q_min[i]; }
        if (s_q_max[i] > hi) { hi = s_q_max[i]; }
    }
    return (uint16_t)(hi - lo);
}

lead_state_t ecg_signal_lead_state(void)
{
    /* No lead-off hardware exists in this design, so the firmware can only say
     * the waveform looks unusable. Reporting DISCONNECTED would be inventing a
     * measurement nobody took; reporting CONNECTED would be worse. */
    if (s_saturated || ecg_signal_peak_to_peak() < ECG_FLATLINE_PTP_CODES) {
        return LEAD_SIGNAL_POOR;
    }
    return LEAD_UNKNOWN;
}

bool ecg_signal_saturated(void)
{
    return s_saturated;
}

uint32_t ecg_signal_beat_count(void)
{
    return s_beat_count;
}

/* -------------------------------------------------------------- main entry */

void ecg_signal_process(uint16_t raw_adc_code, ecg_sample_t *out)
{
    int32_t hp;
    int32_t notched;
    int32_t display;
    int32_t qrs;
    uint32_t energy;
    int32_t beat;
    bool r_peak;
    uint32_t beat_index;

    hp = remove_baseline((int32_t)raw_adc_code);

    /* Display branch: its own faster baseline tracker, then the 50 Hz comb.
     * The QRS branch below still runs on hp (0.62 Hz) exactly as before. */
    notched = box_run(&s_comb, remove_display_baseline((int32_t)raw_adc_code));
    display = notched;

    /* The QRS branch takes the baseline-removed signal, NOT the display signal.
     * The display comb is simultaneously the 22 Hz low-pass, so branching the
     * detector off it would band-limit the QRS twice and remove the very energy
     * the detector needs. Mains rejection on this branch comes from the QRS
     * bandpass itself, measured at -29 dB at 50 Hz. */
    qrs = box_run(&s_lp_qrs, qrs_highpass(hp));
    energy = integrate_qrs(qrs);
    beat = detect_qrs(energy);
    r_peak = (beat != 0);
    beat_index = s_sample_index;
    if (beat < 0) {
        beat_index = s_sample_index - (uint32_t)(-beat);
    }

    if (raw_adc_code <= ECG_RAIL_LOW_CODE || raw_adc_code >= ECG_RAIL_HIGH_CODE) {
        if (++s_rail_streak >= ECG_MS_TO_SAMPLES(200U)) {
            s_saturated = true;
        }
    } else {
        s_rail_streak = 0U;
        s_saturated = false;
    }

    update_quality((int16_t)display);

    out->raw = raw_adc_code;
    out->mv = (int16_t)ECG_RAW_TO_MV(raw_adc_code);
    out->display = (int16_t)clamp_i16(display);
    out->energy = energy;
    out->r_peak = r_peak;
    out->sample_index = r_peak ? beat_index : s_sample_index;
    s_sample_index++;
    s_detect_age++;
}
