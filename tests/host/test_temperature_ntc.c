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
#define TEMP_SENSOR_MODEL TEMP_MODEL_NTC_YSI400

#include <stdint.h>

#include "ctest.h"

#include "temperature/temperature.h"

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
    CHECK(TEMP_SENSOR_MODEL != TEMP_MODEL_UNCALIBRATED);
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

CTEST_MAIN("temperature (YSI 400 NTC model)")
{
    test_calibrated_flag_and_validity();
    test_transfer_function_against_the_netlist();
    test_conversion_is_monotonic();
    test_out_of_range_is_rejected();
}
