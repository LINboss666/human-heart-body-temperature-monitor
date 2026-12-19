/*
 * Host tests for the YSI 400 NTC on PA1 10-point calibration model
 * (App/temperature/ysi400_pa1.h), the shipping temperature model.
 *
 * Acceptance points (ADC -> temperature), the given 8 points plus the
 * extrapolated 34.0 C and 42.5 C range ends:
 *   3857 -> 34.0 C, 3436 -> 35.0 C, 3018 -> 36.0 C, 2596 -> 37.0 C,
 *   2180 -> 38.0 C, 1763 -> 39.0 C, 1353 -> 40.0 C,  936 -> 41.0 C,
 *    531 -> 42.0 C,  327 -> 42.5 C.
 * Plus: descending interpolation, 0.1 C half-up rounding, moving-average
 * filtering, 100 ms update cadence, out-of-range rejection without clamping,
 * open-probe threshold and automatic recovery, and the compile-time guards.
 */
#define TEMP_SENSOR_MODEL TEMP_MODEL_ID_NTC_YSI400_PA1

#include <stdint.h>

#include "ctest.h"

#include "temperature/temperature.h"
#include "temperature/ysi400_pa1.h"

typedef char pa1_test_thresholds_must_be_3950_and_200[
    (TEMP_ADC_OPEN_THRESHOLD == 3950U && TEMP_ADC_SHORT_THRESHOLD == 200U) ? 1 : -1];
typedef char pa1_update_period_must_be_100ms[
    (TEMP_UPDATE_PERIOD_MS == 100U && TEMP_AVERAGE_WINDOW == 100U) ? 1 : -1];

static void fill(uint16_t code, uint32_t samples)
{
    uint32_t i;
    for (i = 0U; i < samples; i++) {
        temperature_feed(code);
    }
}

static void fill_windows(uint16_t code, uint32_t windows)
{
    fill(code, windows * (uint32_t)TEMP_AVERAGE_WINDOW);
}

/* Convert through the pure table function. */
static int16_t conv(uint16_t code)
{
    int16_t centi = -1;
    if (!Ysi400Pa1Convert(code, &centi)) {
        centi = -1;
    }
    return centi;
}

static void test_ten_acceptance_points(void)
{
    static const struct { uint16_t code; int16_t c10; } pts[] = {
        { 3857U, 340 },
        { 3436U, 350 }, { 3018U, 360 }, { 2596U, 370 }, { 2180U, 380 },
        { 1763U, 390 }, { 1353U, 400 }, {  936U, 410 }, {  531U, 420 },
        {  327U, 425 },
    };
    size_t i;

    CTEST_CASE("the 10 table codes convert to exactly 34.0 .. 42.5 C");
    for (i = 0U; i < sizeof(pts) / sizeof(pts[0]); i++) {
        int16_t centi = conv(pts[i].code);
        CHECK_EQ(centi, (int16_t)(pts[i].c10 * 10));
        CHECK_EQ((int16_t)((centi + 5) / 10), pts[i].c10);
    }
}

static void test_interpolation_is_descending_and_linear(void)
{
    int16_t a, b, mid, q1, q3;

    CTEST_CASE("temperature rises as the code falls (descending lookup)");
    a = conv(3018U);    /* 36.0 C */
    b = conv(2596U);    /* 37.0 C */
    CHECK(b > a);

    CTEST_CASE("midpoint between 36 and 37 C codes is 36.5 C");
    mid = (int16_t)((3018 + 2596) / 2);      /* 2807 */
    CHECK_EQ(conv((uint16_t)mid), 3650);

    CTEST_CASE("quarter points interpolate linearly");
    q1 = 3018 - (3018 - 2596) / 4;           /* 36.25 C */
    q3 = 3018 - (3 * (3018 - 2596)) / 4;     /* 36.75 C */
    CHECK_EQ(conv((uint16_t)q1), 3625);
    CHECK_EQ(conv((uint16_t)q3), 3675);

    CTEST_CASE("the extrapolated 34.0 C and 42.5 C segments interpolate too");
    /* Midpoint 3436..3857 = 3646 -> 34.5 C; midpoint 531..327 = 429 -> 42.25 C. */
    CHECK_EQ(conv((uint16_t)((3436 + 3857) / 2)), 3450);
    CHECK_EQ(conv((uint16_t)((531 + 327) / 2)), 4225);
}

static void test_half_up_rounding_to_tenth(void)
{
    int16_t c10 = 0;

    CTEST_CASE("0.05 C is rounded half up to the next 0.1 C");
    /* 36.45 C is 45% from 36.0 to 37.0: code = 3018 - 0.45*422 = 2828.1 */
    CHECK(Ysi400Pa1ConvertC10(2828U, &c10));
    CHECK_EQ(c10, 365);                      /* 36.45 -> 36.5 */
    CHECK(Ysi400Pa1ConvertC10(2831U, &c10));
    CHECK_EQ(c10, 364);                      /* 36.44 -> 36.4 */
    CHECK(Ysi400Pa1ConvertC10(2596U, &c10));
    CHECK_EQ(c10, 370);
}

static void test_out_of_range_is_rejected_not_clamped(void)
{
    int16_t centi = 0;
    int16_t c10 = 0;

    CTEST_CASE("codes beyond 34.0 / 42.5 C are rejected, not clamped");
    CHECK(!Ysi400Pa1Convert(3858U, &centi));    /* just colder than 34.0 C */
    CHECK(!Ysi400Pa1Convert(326U, &centi));     /* just hotter than 42.5 C */
    CHECK(!Ysi400Pa1Convert(4095U, &centi));    /* open probe ~3.3 V */
    CHECK(!Ysi400Pa1Convert(0U, &centi));       /* shorted probe */
    CHECK(!Ysi400Pa1ConvertC10(3858U, &c10));
    CHECK(!Ysi400Pa1ConvertC10(326U, &c10));
}

static void test_smoke_exact_table_points_through_service(void)
{
    temperature_t t;

    CTEST_CASE("the service reports each acceptance point after settling");
    {
        static const uint16_t codes[] = { 3857U, 3436U, 3018U, 2596U, 2180U, 1763U, 1353U, 936U, 531U, 327U };
        static const int16_t c10[]     = { 340,   350,   360,   370,   380,   390,   400,   410,  420,  425 };
        size_t i;
        for (i = 0U; i < sizeof(codes) / sizeof(codes[0]); i++) {
            temperature_init();
            fill_windows(codes[i], TEMP_MOVING_AVERAGE_POINTS + 2U);
            temperature_get(&t);
            CHECK(t.valid);
            CHECK_EQ(t.c10, c10[i]);
            CHECK_EQ(t.raw, codes[i]);
            CHECK_EQ(t.filtered_raw, codes[i]);
        }
    }
}

static void test_100ms_cadence_and_moving_average(void)
{
    temperature_t t;

    CTEST_CASE("one update per 100 ms window (100 samples)");
    temperature_init();
    fill(2596U, 99U);
    temperature_get(&t);
    CHECK_EQ(t.updates, 0U);
    fill(2596U, 1U);
    temperature_get(&t);
    CHECK_EQ(t.updates, 1U);
    fill(2596U, 100U);
    temperature_get(&t);
    CHECK_EQ(t.updates, 2U);

    CTEST_CASE("a single-window glitch is smoothed by the moving average");
    temperature_init();
    fill_windows(2596U, 5U);                 /* steady 37.0 C */
    fill_windows(1763U, 1U);                 /* one 100 ms window at 39.0 C */
    temperature_get(&t);
    /* 10-point moving average, 6 readings so far:
     * (5*3700 + 3900)/6 = 3733 centi = 37.33 C, not 39.0. */
    CHECK_EQ(t.centi_c, 3733);
    CHECK_EQ(t.c10, 373);
    fill_windows(2596U, TEMP_MOVING_AVERAGE_POINTS);   /* flush the glitch */
    temperature_get(&t);
    CHECK_EQ(t.c10, 370);
}

static void test_display_deadband_stops_flicker(void)
{
    temperature_t t;

    CTEST_CASE("small ripple below the dead-band does not move the shown value");
    temperature_init();
    fill_windows(2596U, TEMP_MOVING_AVERAGE_POINTS + 2U);   /* 37.0 C steady */
    temperature_get(&t);
    CHECK_EQ(t.c10, 370);
    {
        int16_t before = t.centi_c;
        int16_t shown = t.c10;
        uint32_t k;
        /* Alternate 0.06 C around the settled value: within the 0.08 C
         * dead-band, so the displayed tenth must not toggle. */
        for (k = 0U; k < 8U; k++) {
            fill_windows((k & 1U) ? 2596U : 2602U, 1U);
            temperature_get(&t);
            CHECK_EQ(t.c10, shown);
        }
        (void)before;
    }
}

static void test_open_threshold_and_auto_recovery(void)
{
    temperature_t t;

    CTEST_CASE("open probe (>= 3950) faults within the confirm windows");
    temperature_init();
    fill_windows(4095U, 1U);                 /* first window: no latch yet */
    temperature_get(&t);
    CHECK(!t.probe_fault);
    CHECK(!t.valid);
    CHECK_EQ(t.state, TEMP_PROBE_FAULT);
    fill_windows(4095U, 1U);                 /* second window latches */
    temperature_get(&t);
    CHECK(t.probe_fault);
    CHECK(!t.valid);

    CTEST_CASE("re-inserted probe recovers automatically after the healthy run");
    fill_windows(2596U, TEMP_PROBE_OK_CONFIRM_WINDOWS);
    temperature_get(&t);
    CHECK(!t.probe_fault);
    CHECK(t.valid);
    CHECK_EQ(t.state, TEMP_OK);
    CHECK_EQ(t.c10, 370);
}

static void test_threshold_boundaries(void)
{
    static const struct { uint16_t code; bool fault_band; bool valid; } cases[] = {
        { 100U,  true,  false },   /* short band */
        { 200U,  true,  false },   /* short threshold, inclusive */
        { 201U,  false, false },   /* inside short gate but below table low (327) */
        { 326U,  false, false },
        { 327U,  false, true  },   /* 42.5 C (extrapolated end) */
        { 531U,  false, true  },   /* 42.0 C */
        { 2596U, false, true  },   /* 37.0 C */
        { 3436U, false, true  },   /* 35.0 C */
        { 3857U, false, true  },   /* 34.0 C (extrapolated end) */
        { 3858U, false, false },
        { 3950U, true,  false },   /* open threshold, inclusive */
        { 4095U, true,  false },
    };
    size_t i;

    CTEST_CASE("thresholds reject out-of-range codes, never clamp");
    for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
        temperature_t t;
        temperature_init();
        fill_windows(cases[i].code, 1U);
        temperature_get(&t);
        CHECK_EQ(t.valid, cases[i].valid);
        if (!cases[i].valid) {
            CHECK_EQ(t.state, TEMP_PROBE_FAULT);
            CHECK_EQ(t.centi_c, 0);
        }
        if (cases[i].fault_band) {
            fill_windows(cases[i].code, 1U);
            temperature_get(&t);
            CHECK(t.probe_fault);
        }
    }
}

static void test_mv_helper(void)
{
    CTEST_CASE("code -> pin millivolts matches 3.3 V / 4095");
    CHECK_EQ(Ysi400Pa1CodeToMv(3436U), (uint16_t)2769);   /* 2.769 V */
    CHECK_EQ(Ysi400Pa1CodeToMv(531U), (uint16_t)428);     /* 0.428 V */
    CHECK_EQ(Ysi400Pa1CodeToMv(0U), (uint16_t)0);
}

CTEST_MAIN("temperature (YSI 400 PA1 10-point table)")
{
    test_ten_acceptance_points();
    test_interpolation_is_descending_and_linear();
    test_half_up_rounding_to_tenth();
    test_out_of_range_is_rejected_not_clamped();
    test_smoke_exact_table_points_through_service();
    test_100ms_cadence_and_moving_average();
    test_display_deadband_stops_flicker();
    test_open_threshold_and_auto_recovery();
    test_threshold_boundaries();
    test_mv_helper();
}
