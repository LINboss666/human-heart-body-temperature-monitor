#include "app.h"

#include "stm32f1xx_hal.h"

#include "acquisition/acquisition.h"
#include "alarm/buzzer.h"
#include "app_config.h"
#include "buttons/buttons.h"
#include "diagnostics/diagnostics.h"
#include "display/oled_bus.h"
#include "ecg/ecg_hr.h"
#include "ecg/ecg_signal.h"
#include "lead/lead_state.h"
#include "protocol/protocol_service.h"
#include "rtc_service/rtc_service.h"
#include "temperature/temperature.h"
#include "uart/uart_link.h"
#include "ui/ui_app.h"

/* AD8232 V0.5 lead-off inputs after fly-wiring: LOP -> PB0, LON -> PB1.
 * Read high (external 10k pull-up) means that lead is off. */
#define ECG_LOP_PORT                 GPIOB
#define ECG_LOP_PIN                  GPIO_PIN_0
#define ECG_LON_PORT                 GPIOB
#define ECG_LON_PIN                  GPIO_PIN_1

/*
 * Cooperative super-loop, no RTOS, no heap.
 *
 * The ordering is the design: hardware produces samples continuously and the
 * loop drains as much as is pending each pass, so UI work or a blocking UART
 * frame delays processing but never loses samples while the 128 ms block budget
 * holds. That budget is what makes skipping a cooperative scheduler defensible
 * here rather than lazy.
 */

static bool     s_recording;
static uint32_t s_recording_start_ms;
static uint32_t s_session_seconds;
static bool     s_app_started;
static bool     s_sampling;

/* Latched when a lead-off is confirmed, cleared when the detector has actually
 * re-run settling + calibration. It decouples the re-prep from how long the
 * detach lasted: while a lead is off the detector keeps ageing (its own age
 * counter advances with every sample), so by the time a reconnection completes
 * through RECONNECT_WAIT -> SIGNAL_POOR -> CONNECTED the settle+calibrate window
 * would already be behind it. This flag is what forces the re-prep at the
 * reconnect instead of at the detach. */
static bool     s_detach_pending;

static void consume_blocks(uint32_t now_ms)
{
    const uint16_t *words;
    uint16_t frames;
    uint32_t first;
    uint8_t guard;

    /* Bounded so a stalled consumer cannot livelock the loop away from the UI. */
    for (guard = 0U; guard < ACQ_BLOCK_COUNT; guard++) {
        ecg_sample_t es;
        ecg_hr_t hr;
        temperature_t temp;

        if (!acquisition_take_block(&words, &frames, &first)) {
            return;
        }

        for (uint16_t i = 0U; i < frames; i++) {
            /* Rank 1 is channel 0 (ECG) and rank 2 is channel 1 (temperature),
             * so index 2i is ECG and 2i+1 is temperature. This interleave is the
             * reason the DMA length is an even number of frames. */
            uint16_t ecg_code = words[(i * 2U)];
            uint16_t temp_code = words[(i * 2U) + 1U];

            ecg_signal_process(ecg_code, &es);

            hr = *ecg_hr_current();
            /* Beats are only offered to the RR tracker while the leads are a
             * confirmed, connected, usable pair. Dropping them here (rather than
             * only zeroing the output) stops a SIGNAL_POOR / DISCONNECTED spell
             * from accumulating RR intervals that would turn "valid" again the
             * instant the lead returns. */
            if (es.r_peak && lead_state_hr_allowed()) {
                ecg_hr_notify_beat(es.sample_index, &hr);
            }
            ecg_hr_tick(es.sample_index, &hr);

            /* Gate the reading the instant the leads are not a confirmed,
             * connected, usable pair, so a stale HR never reaches the wire. */
            if (!lead_state_hr_allowed()) {
                hr.valid = false;
                hr.bpm = 0U;
                hr.state = HR_INVALID;
            }

            temperature_feed(temp_code);

            if (ui_app_on_ecg_page()) {
                ui_app_push_waveform(es.display, es.sample_index);
            }
            protocol_service_push_sample(&es, &hr);
        }

        /* One refresh of the slower services per block, not per sample. */
        temperature_get(&temp);
        {
            diagnostics_t *d = diagnostics();
            const ecg_hr_t *h = ecg_hr_current();

            /* Frames produced, not beats detected: one frame is one ECG sample. */
            d->ecg_samples = acquisition_frames_produced();
            /* Heart rate is only valid when the lead state machine says the
             * electrodes are confirmed, connected and the signal is usable. */
            d->hr_bpm = (h->valid && lead_state_hr_allowed()) ? h->bpm : 0U;
            d->hr_valid = h->valid && lead_state_hr_allowed();
            d->hr_state = d->hr_valid ? (uint8_t)h->state : (uint8_t)HR_INVALID;
            d->lead_state = (uint8_t)lead_state_wire();
            d->lead_internal = (uint8_t)lead_state_internal();
            d->lead_raw = (lead_state_lo_plus() ? 1U : 0U)
                        | (lead_state_lo_minus() ? 2U : 0U);
            d->temp_centi = temp.centi_c;
            d->temp_raw = temp.raw;
            d->temp_valid = temp.valid;
            d->temp_state = (uint8_t)temp.state;
            d->temp_uncalibrated = !temp.calibrated;
            d->adc_running = acquisition_is_running();
            d->adc_calibrated = acquisition_calibrated();
            d->dma_blocks = acquisition_frames_produced() / ACQ_FRAMES_PER_BLOCK;
            d->dma_dropped = acquisition_dropped_blocks();
            d->oled_address = oled_bus_address_7bit();
            d->rtc_valid = rtc_service_is_valid();
            d->notch = (uint8_t)ecg_signal_get_notch();
        }
        (void)now_ms;
    }
}

/*
 * Sample the two lead-off inputs once per main-loop pass (about every
 * APP_TICK_PERIOD_MS), drive the debounce state machine on a monotonic clock,
 * and react to hardware lead events. Everything here runs in main-loop context,
 * never in an ISR, and never touches the sample counter -- so a detach/re-attach
 * cannot rewind the RAW time axis.
 *
 * Conservative boundary: this samples the GPIO now, then consume_blocks() drains
 * up to two DMA blocks (128 ms each) whose samples were captured *before* this
 * read. A lead that just dropped is therefore seen here first and the whole
 * drained block is gated as untrusted -- an over-invalidation, never an under-
 * one. A lead that just returned is only trusted after the reconnect settle
 * window plus the detector's own 2 s settle + 2 s calibrate, which re-establishes
 * trust from scratch rather than treating a 128 ms history as synchronised.
 */
static void lead_poll(uint32_t now_ms)
{
    diagnostics_t *d = diagnostics();
    bool lop = (HAL_GPIO_ReadPin(ECG_LOP_PORT, ECG_LOP_PIN) != GPIO_PIN_RESET);
    bool lon = (HAL_GPIO_ReadPin(ECG_LON_PORT, ECG_LON_PIN) != GPIO_PIN_RESET);
    bool poor = ecg_signal_saturated()
             || ecg_signal_peak_to_peak() < ECG_FLATLINE_PTP_CODES;
    lead_internal_t cur;

    (void)lead_state_update(lop, lon, poor, now_ms);
    cur = lead_state_internal();

    d->lead_state = (uint8_t)lead_state_wire();
    d->lead_internal = (uint8_t)cur;
    d->lead_raw = (lop ? 1U : 0U) | (lon ? 2U : 0U);

    /* A confirmed lead-off latches a pending re-prep... */
    if (cur == LEAD_INT_DISCONNECTED) {
        s_detach_pending = true;
    }
    /* ...and the re-prep fires the moment a usable connection is re-established,
     * whether it came straight from DISCONNECTED or through SIGNAL_POOR. It fires
     * here, on the transition into CONNECTED, not on the transition out of
     * DISCONNECTED, so the settle + calibrate windows are measured from the
     * reconnect and cannot be skipped by a long detach. A signal-quality flap
     * (SIGNAL_POOR <-> CONNECTED) never sets or clears this flag, so it cannot
     * keep resetting the detector and throwing away the quality history. */
    if (cur == LEAD_INT_CONNECTED && s_detach_pending) {
        s_detach_pending = false;
        ecg_signal_reset_detection();
    }

    /* Same-round invalidation: the moment the gate closes, the internal reading,
     * the diagnostics snapshot, the UI and the protocol's pending HR cache all
     * drop the reading in this pass, so no STATUS or ECG_BATCH built between two
     * DMA blocks can carry a heart rate the lead state machine has just revoked.
     * This is what the per-sample gate in consume_blocks() cannot cover, because
     * that only runs when a fresh DMA block arrives. */
    if (!lead_state_hr_allowed()) {
        ecg_hr_invalidate();
        d->hr_valid = false;
        d->hr_bpm = 0U;
        d->hr_state = (uint8_t)HR_INVALID;
        protocol_service_invalidate_hr();
    }
}

void App_Init(void)
{
    diagnostics_init();

    /* Controller profile and address probe must happen before OLED_Init, which
     * reads both. A panel that does not answer is recorded, not fatal. */
    oled_bus_apply_profile((oled_controller_t)OLED_CONTROLLER_SELECTED);
    (void)oled_bus_scan();

    buttons_init();
    ecg_signal_reset();
    ecg_hr_reset(HR_BPM_LOW_DEFAULT, HR_BPM_HIGH_DEFAULT);
    lead_state_init(ECG_LEAD_INPUTS_VERIFIED != 0);
    s_detach_pending = false;
    temperature_init();
    rtc_service_init();
    diagnostics()->rtc_unavailable = !rtc_service_is_available();
    if (rtc_service_sync_failed()) {
        /* RTC register synchronisation never completed, so this boot could not
         * read the counter and the clock is reported unset. Everything else can
         * still run. The count reaches the PC inside STATUS (protocol_errors) and
         * the code is held in last_error_code, which no screen renders yet -- this
         * is a bench-visible breadcrumb, not a user-facing message. Noted here
         * rather than in restore() because diagnostics_init() has not run at
         * MX_RTC_Init() time and would erase it. */
        diagnostics_note_error(DIAG_ERR_RTC_SYNC);
    }
    buzzer_init();
    protocol_service_init();
    ui_app_init();

    s_sampling = false;
    s_recording = false;
    s_app_started = true;
    s_recording_start_ms = HAL_GetTick();

    /* Sampling is ON by default at power-up: the ADC/TIM3/DMA chain, lead
     * detection, temperature and HR all run immediately, so the board shows the
     * ECG trace and live temperature without a key press (course setup: power
     * on with electrodes attached and the screen already shows the waveform).
     * The UART batch stream still waits for the PC's START_STREAM so a connected
     * host sees a clean beginning; the keypad long-press remains start/stop. */
    if (App_SamplingStart(SAMPLE_SRC_LOCAL)) {
        protocol_service_set_streaming(false);
    }
}

bool App_Sampling(void)
{
    return s_sampling;
}

bool App_SamplingStart(uint8_t source)
{
    uint16_t low = HR_BPM_LOW_DEFAULT;
    uint16_t high = HR_BPM_HIGH_DEFAULT;
    bool keep_debug;

    if (s_sampling) {
        /* Already sampling (boot default): host START_STREAM only opens the
         * UART batch stream, then announces the running state to the host. */
        protocol_service_set_streaming(true);
        protocol_service_report_sampling(true, source);
        return true;
    }

    /* Re-read the configured alarm bands so a SET_CONFIG/OLED edit survives a
     * stop/start, and reset only the detector state: the sample index keeps
     * counting across a stop so the host's time axis does not rewind. */
    protocol_service_get_config(NULL, &low, &high, NULL, NULL);
    ecg_signal_reset_detection();
    ecg_hr_reset((low != 0U) ? low : HR_BPM_LOW_DEFAULT,
                 (high != 0U) ? high : HR_BPM_HIGH_DEFAULT);
    lead_state_init(ECG_LEAD_INPUTS_VERIFIED != 0);
    s_detach_pending = false;
    keep_debug = temperature_debug_enabled();
    temperature_init();
    temperature_debug_set(keep_debug);

    if (!acquisition_start()) {
        /* Calibration or DMA arming failed. Everything that does not need the
         * ADC still runs; adc_running stays clear on the STATUS page and in the
         * STATUS packet, and the reason is held in last_error_code. */
        diagnostics_note_error(DIAG_ERR_ACQUISITION_START);
        return false;
    }

    s_sampling = true;
    diagnostics()->adc_running = acquisition_is_running();
    diagnostics()->adc_calibrated = acquisition_calibrated();
    App_SetRecording(true);
    protocol_service_set_streaming(true);
    protocol_service_report_sampling(true, source);
    return true;
}

void App_SamplingStop(uint8_t source)
{
    bool keep_debug;

    if (!s_sampling) {
        protocol_service_set_streaming(false);
        return;
    }

    acquisition_stop();
    s_sampling = false;
    App_SetRecording(false);
    protocol_service_set_streaming(false);

    /* Drop live values at once: with the chain stopped no block will refresh
     * them, so a stale HR or temperature must not survive on OLED or wire. */
    ecg_hr_invalidate();
    protocol_service_invalidate_hr();
    keep_debug = temperature_debug_enabled();
    temperature_init();
    temperature_debug_set(keep_debug);
    {
        diagnostics_t *d = diagnostics();

        d->adc_running = false;
        d->streaming = false;
        d->hr_valid = false;
        d->hr_bpm = 0U;
        d->hr_state = (uint8_t)HR_INVALID;
        d->temp_valid = false;
        d->temp_centi = 0;
        d->temp_state = (uint8_t)TEMP_UNCALIBRATED;
        d->temp_raw = 0U;
    }
    protocol_service_report_sampling(false, source);
}

void App_ToggleSampling(void)
{
    if (s_sampling) {
        App_SamplingStop(SAMPLE_SRC_LOCAL);
    } else {
        (void)App_SamplingStart(SAMPLE_SRC_LOCAL);
    }
}

void App_SetRecording(bool on)
{
    if (on == s_recording) {
        return;
    }
    s_recording = on;
    s_recording_start_ms = HAL_GetTick();
    s_session_seconds = 0U;
    diagnostics()->recording = on;
}

bool App_Recording(void)
{
    return s_recording;
}

uint32_t App_SessionSeconds(void)
{
    return s_session_seconds;
}

void App_Loop(void)
{
    uint32_t now_ms = HAL_GetTick();

    if (!s_app_started) {
        return;
    }

    buttons_scan(now_ms);
    uart_link_rx_pump();
    lead_poll(now_ms);
    consume_blocks(now_ms);
    rtc_service_poll(now_ms);
    protocol_service_poll(now_ms);
    ui_app_update(now_ms);

    /* Audible alarm: abnormal heart rate or abnormal body temperature.
     * Heart-rate buzzer rule: only a rate that is actually displayed as a valid
     * number may alarm, and it alarms strictly on the value -- below 60 bpm or
     * above 100 bpm. "心率 --" (invalid / ACQUIRING / lead-off / stopped) never
     * sounds. Value-based instead of state-word-based so changing the display
     * hint bands cannot shift when the buzzer fires. */
    {
        const diagnostics_t *alarm_d = diagnostics();
        bool hr_alarm = alarm_d->hr_valid
                     && (alarm_d->hr_bpm > 0U)
                     && ((alarm_d->hr_bpm < HR_ALARM_LOW_BPM)
                         || (alarm_d->hr_bpm > HR_ALARM_HIGH_BPM));
        bool temp_alarm = alarm_d->temp_valid
                       && (alarm_d->temp_state == (uint8_t)TEMP_LOW
                           || alarm_d->temp_state == (uint8_t)TEMP_HIGH);
        buzzer_poll(now_ms, hr_alarm || temp_alarm);
    }

    if (s_recording) {
        s_session_seconds = (uint32_t)(now_ms - s_recording_start_ms) / 1000U;
        diagnostics()->session_seconds = s_session_seconds;
    }
    if (!s_sampling) {
        /* Stopped: consume_blocks() never runs, so refresh the status fields it
         * normally owns from the last state instead of leaving stale values. */
        diagnostics_t *d = diagnostics();

        d->adc_running = acquisition_is_running();
        d->adc_calibrated = acquisition_calibrated();
        d->ecg_samples = acquisition_frames_produced();
        d->dma_blocks = acquisition_frames_produced() / ACQ_FRAMES_PER_BLOCK;
        d->dma_dropped = acquisition_dropped_blocks();
        d->temp_valid = false;
        d->temp_centi = 0;
        d->temp_state = (uint8_t)TEMP_UNCALIBRATED;
        d->temp_raw = 0U;
        d->temp_uncalibrated = false;
        d->hr_valid = false;
        d->hr_bpm = 0U;
        d->hr_state = (uint8_t)HR_INVALID;
        d->lead_state = (uint8_t)lead_state_wire();
        d->lead_internal = (uint8_t)lead_state_internal();
    }
    diagnostics()->uptime_seconds = now_ms / 1000U;
    diagnostics()->streaming = protocol_service_streaming();
    diagnostics()->uart_rx_overruns = uart_link_rx_overruns();
}
