/*
 * The temperature module compiled against the YSI 400 NTC front-end model.
 *
 * The transfer function is derived from the schematic netlist:
 *
 *   VEXC = 3.3 * 10k/(75k+15k+10k) = 0.3300 V
 *   VREF = 3.3 * 10k/(200k+10k+1.5k+10k) = 0.1490 V
 *   SENSE = VEXC * R/(1300+R)
 *   TEMP_OUT = 19.182 * SENSE - 18.182 * VREF
 *
 * The expected ADC codes below come from evaluating that function against the
 * public YSI 400 R-T table, so the assertions describe a real probe, not a
 * placeholder. Tolerance is one display step (0.1 C) plus a little for the
 * integer table look-up.
 */
#define TEMP_SENSOR_MODEL TEMP_MODEL_ID_NTC_YSI400

#include <stdint.h>

#include "ctest.h"

#include "temperature/temperature.h"

/* The thresholds this binary exercises must be the derived pair, not the
 * placeholder 4031/64 branch; a wrong model id in #if breaks the build here. */
typedef char ntc_test_thresholds_must_be_1750_and_120[
    (TEMP_ADC_OPEN_THRESHOLD == 1750U && TEMP_ADC_SHORT_THRESHOLD == 120U) ? 1 : -1];

static void settle(uint16_t code)
{
    uint32_t i;
    for (i = 0U; i < TEMP_AVERAGE_WINDOW; i++) {
        temperature_feed(code);
    }
}

/* Feed `code` for `windows` completed averaging windows. */
static void fill(uint16_t code, uint32_t windows)
{
    uint32_t i;
    for (i = 0U; i < windows * TEMP_AVERAGE_WINDOW; i++) {
        temperature_feed(code);
    }
}

static int16_t convert(uint16_t code)
{
    temperature_t t;
    temperature_init();
    settle(code);
    temperature_get(&t);
    return t.centi_c;
}

static void test_calibrated_flag_and_validity(void)
{
    temperature_t t;

    CTEST_CASE("NTC model reports calibrated and valid on a healthy code");
    temperature_init();
    CHECK(TEMP_SENSOR_MODEL != TEMP_MODEL_ID_UNCALIBRATED);
    settle(757U);                      /* ~37.0 C */
    temperature_get(&t);
    CHECK(t.calibrated);
    CHECK(t.valid);
    CHECK_EQ(t.state, TEMP_OK);
}

static void test_transfer_function_against_the_netlist(void)
{
    /* (ADC code, expected centi-C) from the netlist-derived transfer function
     * evaluated at the public YSI 400 table points. */
    static const struct { uint16_t code; int16_t centi; } cases[] = {
        { 1619U, 2500 },   /* 25.0 C */
        { 1262U, 3000 },   /* 30.0 C */
        {  898U, 3500 },   /* 35.0 C */
        {  757U, 3700 },   /* 37.0 C */
        {  536U, 4000 },   /* 40.0 C */
        {  185U, 4500 },   /* 45.0 C, the top of the table */
    };
    size_t i;

    CTEST_CASE("known ADC codes map to the expected body temperature");
    for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int16_t got = convert(cases[i].code);
        int16_t diff = got - cases[i].centi;
        CHECK((diff >= -15) && (diff <= 15));   /* within 0.15 C */
    }
}

static void test_conversion_is_monotonic(void)
{
    /* Resistance falls as temperature rises, so TEMP_OUT (and the ADC code)
     * also fall: a rising code means a falling temperature. */
    int16_t a, b, c;

    CTEST_CASE("a falling ADC code produces a rising temperature");
    a = convert(1619U);   /* ~25 C */
    b = convert( 898U);   /* ~35 C */
    c = convert( 185U);   /* ~45 C */
    CHECK(a < b);
    CHECK(b < c);
}

static void test_out_of_range_is_rejected(void)
{
    temperature_t t;

    CTEST_CASE("a shorted probe (0 code) is a probe fault, not a temperature");
    temperature_init();
    fill(0U, TEMP_PROBE_FAULT_CONFIRM_WINDOWS);
    temperature_get(&t);
    CHECK(!t.valid);
    CHECK(t.probe_fault);

    CTEST_CASE("an open probe (full scale) is a probe fault, not a temperature");
    temperature_init();
    fill(4095U, TEMP_PROBE_FAULT_CONFIRM_WINDOWS);
    temperature_get(&t);
    CHECK(!t.valid);
    CHECK(t.probe_fault);
}

/*
 * Boundary sweep around the two derived probe thresholds (1750 / 120) and the
 * healthy mid-band point 757. Each row is one completed averaging window of a
 * constant code, so the expected state is exactly what temperature.c should
 * report for that averaged input:
 *   <= 120        short band  -> no temperature, TEMP_PROBE_FAULT, never HIGH
 *   121..1749     in band; 121 saturates at the 45 C table top (TEMP_HIGH),
 *                 1749 is colder than the table (conversion refused -> fault)
 *   >= 1750       open band   -> no temperature, TEMP_PROBE_FAULT, never HIGH
 * The thresholds themselves are derived from the schematic transfer function,
 * not measured on hardware.
 */
typedef struct {
    uint16_t      code;
    bool          valid;
    temp_state_t  state;
    bool          fault_band;   /* counts toward the confirmed probe fault */
    int16_t       centi;        /* expected when valid (0 when not) */
} boundary_case_t;

static void test_probe_threshold_boundaries(void)
{
    static const boundary_case_t cases[] = {
        {  100U, false, TEMP_PROBE_FAULT, true,     0 },
        {  119U, false, TEMP_PROBE_FAULT, true,     0 },
        {  120U, false, TEMP_PROBE_FAULT, true,     0 },  /* short threshold, inclusive */
        {  121U, true,  TEMP_HIGH,        false, 4500 },  /* just above: >45 C table-top clamp */
        {  757U, true,  TEMP_OK,          false, 3700 },  /* ~37.0 C */
        { 1749U, false, TEMP_PROBE_FAULT, false,    0 },  /* below open, colder than table */
        { 1750U, false, TEMP_PROBE_FAULT, true,     0 },  /* open threshold, inclusive */
        { 1751U, false, TEMP_PROBE_FAULT, true,     0 },
        { 1800U, false, TEMP_PROBE_FAULT, true,     0 },
    };
    size_t i;

    CTEST_CASE("every boundary is classified per its threshold, never as a fake temperature");
    for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
        temperature_t t;
        int16_t diff;

        temperature_init();
        fill(cases[i].code, 1U);
        temperature_get(&t);

        CHECK_EQ(t.valid, cases[i].valid);
        CHECK_EQ(t.state, cases[i].state);
        /* An out-of-band code is never allowed to surface as TEMP_HIGH with
         * degrees, even on the first window before the fault latch. */
        if (cases[i].state == TEMP_PROBE_FAULT) {
            CHECK(!t.valid);
            CHECK(t.state != TEMP_HIGH);
            CHECK_EQ(t.centi_c, 0);
            /* One window can never have confirmed the latch yet. */
            CHECK(!t.probe_fault);
        }
        if (cases[i].valid) {
            diff = (int16_t)(t.centi_c - cases[i].centi);
            CHECK(diff >= -15 && diff <= 15);
        }
        CHECK_EQ(t.raw, cases[i].code);
    }

    CTEST_CASE("confirmation and recovery follow the fault band, window by window");
    for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
        temperature_t t;
        uint32_t w;

        temperature_init();
        fill(cases[i].code, TEMP_PROBE_FAULT_CONFIRM_WINDOWS);
        temperature_get(&t);
        CHECK_EQ(t.probe_fault, cases[i].fault_band);

        if (cases[i].fault_band) {
            /* Latched: still no degrees, still fault, never HIGH. */
            CHECK(!t.valid);
            CHECK_EQ(t.state, TEMP_PROBE_FAULT);
            CHECK_EQ(t.centi_c, 0);

            /* Recovery needs the full healthy run; the first three windows
             * keep the fault verdict and no temperature. */
            for (w = 0U; w < TEMP_PROBE_OK_CONFIRM_WINDOWS - 1U; w++) {
                fill(757U, 1U);
                temperature_get(&t);
                CHECK(t.probe_fault);
                CHECK(!t.valid);
                CHECK_EQ(t.state, TEMP_PROBE_FAULT);
                CHECK_EQ(t.centi_c, 0);
            }
            fill(757U, 1U);
            temperature_get(&t);
            CHECK(!t.probe_fault);
            CHECK(t.valid);
            CHECK_EQ(t.state, TEMP_OK);
            CHECK(t.centi_c >= 3685 && t.centi_c <= 3715);
        } else {
            /* In-band rows either convert (valid, never latched) or are refused
             * by the table without ever confirming a probe fault. 1749 is the
             * latter: its raw code is inside the band but colder than 25 C. */
            CHECK(!t.probe_fault);
            if (cases[i].code == 1749U) {
                CHECK(!t.valid);
                CHECK_EQ(t.state, TEMP_PROBE_FAULT);
            } else {
                CHECK(t.valid);
            }
        }
    }
}

CTEST_MAIN("temperature (YSI 400 NTC model)")
{
    test_calibrated_flag_and_validity();
    test_transfer_function_against_the_netlist();
    test_conversion_is_monotonic();
    test_out_of_range_is_rejected();
    test_probe_threshold_boundaries();
}
