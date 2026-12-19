#include "ysi400_pa1.h"

/* Per-point ADC corrections, kept separate from the table; default all zero. */
static const int16_t s_adjust[YSI400_PA1_POINT_COUNT] = YSI400_PA1_ADJUST_CODES;

uint16_t Ysi400Pa1CodeToMv(uint16_t adc_code)
{
    /* 3.3 V / 4095 codes, rounded to nearest mV: code * 3300 / 4095. */
    uint32_t mv = ((uint32_t)adc_code * 3300UL + 2047UL) / 4095UL;
    return (uint16_t)mv;
}

static uint16_t adjusted_code(uint8_t i)
{
    int32_t c = (int32_t)YSI400_PA1_TABLE[i].code + (int32_t)s_adjust[i];
    if (c < (int32_t)YSI400_PA1_ADC_AT_HIGH_C) {
        c = (int32_t)YSI400_PA1_ADC_AT_HIGH_C;
    }
    if (c > (int32_t)YSI400_PA1_ADC_AT_LOW_C) {
        c = (int32_t)YSI400_PA1_ADC_AT_LOW_C;
    }
    return (uint16_t)c;
}

bool Ysi400Pa1Convert(uint16_t adc_code, int16_t *centi_out)
{
    uint8_t i;

    if (centi_out == 0) {
        return false;
    }

    /* Outside the 10-point window: reject, never clamp to the end points. */
    if (adc_code > YSI400_PA1_ADC_AT_LOW_C || adc_code < YSI400_PA1_ADC_AT_HIGH_C) {
        return false;
    }

    /* Descending code / ascending temperature. Point 0 is the highest code
     * (34.0 C) and the last point the lowest (42.5 C), so a code between two
     * points i and i+1 satisfies code[i] >= adc_code >= code[i+1]. */
    for (i = 0U; i + 1U < YSI400_PA1_POINT_COUNT; i++) {
        uint16_t c_hi = adjusted_code(i);       /* colder, higher code */
        uint16_t c_lo = adjusted_code(i + 1U);  /* hotter, lower code */
        int32_t d_code;
        int32_t d_here;
        int32_t base;
        int32_t step;

        if (c_hi <= c_lo) {
            continue;                           /* degenerate after adjust */
        }
        if (adc_code <= c_hi && adc_code >= c_lo) {
            d_code = (int32_t)c_hi - (int32_t)c_lo;
            d_here = (int32_t)c_hi - (int32_t)adc_code;      /* 0..d_code */
            base   = (int32_t)YSI400_PA1_TABLE[i].temp_c10 * 10;
            step   = (int32_t)YSI400_PA1_TABLE[i + 1U].temp_c10 * 10 - base;
            /* Temperature in 0.01 C, rounded half up. d_here, step >= 0. */
            *centi_out = (int16_t)(base + (d_here * step + d_code / 2) / d_code);
            return true;
        }
    }

    /* If every segment was degenerate (only possible with extreme adjust),
     * still answer the exact end points rather than inventing a value. */
    if (adc_code == adjusted_code(0U)) {
        *centi_out = (int16_t)(YSI400_PA1_TABLE[0].temp_c10 * 10);
        return true;
    }
    if (adc_code == adjusted_code((uint8_t)(YSI400_PA1_POINT_COUNT - 1U))) {
        *centi_out = (int16_t)(YSI400_PA1_TABLE[YSI400_PA1_POINT_COUNT - 1U].temp_c10 * 10);
        return true;
    }
    return false;
}

bool Ysi400Pa1ConvertC10(uint16_t adc_code, int16_t *c10_out)
{
    int16_t centi;

    if (c10_out == 0) {
        return false;
    }
    if (!Ysi400Pa1Convert(adc_code, &centi)) {
        return false;
    }
    /* Half-up rounding to 0.1 C: 36.50 -> 36.5, 36.45 -> 36.5. */
    *c10_out = (int16_t)(((int32_t)centi + 5) / 10);
    return true;
}
