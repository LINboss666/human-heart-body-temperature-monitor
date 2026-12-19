/**
 * @file    ui_app.c
 * @brief   KK_UI integration: page table, custom dashboard + ECG pages, refresh.
 *
 * Page inventory. The root is a CUSTOM dashboard (time + heart rate + body
 * temperature) that opens the main menu on KEY_OK. The library's own HOME
 * template is switched off: it needs a 32x32 XBM per entry, which is four more
 * authored bitmaps plus their verification and their licensing, for decoration
 * on a 64 KB part. The dashboard is drawn as a custom page with KK_OLED
 * primitives, the same mechanism the ECG trace already uses.
 *
 * The ECG page is also a KK_UI custom page because the library has no waveform
 * widget and kk-ui-extend's own instructions forbid adding one. The trace is
 * drawn here with KK_OLED primitives.
 */
#include "ui_app.h"

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "app_config.h"
#include "buttons.h"
#include "diagnostics.h"
#include "ecg_config.h"
#include "ecg_hr.h"
#include "kk_oled.h"
#include "kk_ui.h"
#include "lead_state.h"
#include "oled_bus.h"
#include "protocol.h"
#include "protocol_service.h"
#include "rtc_calendar.h"
#include "rtc_service.h"
#include "temperature.h"
#include "ui_fonts.h"

/*
 * Page numbering follows KK_UI's rule that routes[0] is page ID 1 and ID 0 is
 * invalid, so this enum is the array order plus one rather than a free choice.
 * Being off by one here is the classic way to make every menu entry open its
 * neighbour.
 */
enum {
    PAGE_NONE = 0,        /* KK_UI page ids start at 1, so 0 means "not on a page" */
    PAGE_HOME = 1,        /* info dashboard: time + heart rate + body temperature */
    PAGE_MAIN,
    PAGE_ECG,
    PAGE_TEMP,
    PAGE_STATUS,
    PAGE_DATETIME,
    PAGE_SETTINGS,
    PAGE_ABOUT,
    PAGE_COUNT
};

enum { EVT_APPLY_RTC = 1, EVT_READ_RTC, EVT_STREAM_TOGGLE };

/* ------------------------------------------------------------- page tables */

static const KK_UI_PageRoute routes[] = {
    { KK_UI_PAGE_CUSTOM, 0U },   /* 1 PAGE_HOME     */
    { KK_UI_PAGE_MENU,   0U },   /* 2 PAGE_MAIN     */
    { KK_UI_PAGE_CUSTOM, 1U },   /* 3 PAGE_ECG      */
    { KK_UI_PAGE_INFO,   0U },   /* 4 PAGE_TEMP     */
    { KK_UI_PAGE_INFO,   1U },   /* 5 PAGE_STATUS   */
    { KK_UI_PAGE_MENU,   1U },   /* 6 PAGE_DATETIME */
    { KK_UI_PAGE_MENU,   2U },   /* 7 PAGE_SETTINGS */
    { KK_UI_PAGE_INFO,   2U }    /* 8 PAGE_ABOUT    */
};

/*
 * Editable values. KK_UI_Init refuses to start if a bound value is already
 * outside its declared interval, so each one is seeded inside it and
 * seed_from_rtc() clamps whatever it reads back from the clock.
 */
static int32_t v_year = 2026, v_month = 1, v_day = 1;
static int32_t v_hour = 12, v_minute = 0, v_second = 0;
static int32_t v_notch = 0;                 /* 0 = 50 Hz, 1 = 60 Hz, 2 = off */
static int32_t v_hr_low = HR_BPM_LOW_DEFAULT;
static int32_t v_hr_high = HR_BPM_HIGH_DEFAULT;
/* Held in 0.1 degC so the editor step and its unit stay readable; converted to
 * the service's centi-degrees at the point of use. */
static int32_t v_temp_low_dc = TEMP_CENTI_LOW_DEFAULT / 10;
static int32_t v_temp_high_dc = TEMP_CENTI_HIGH_DEFAULT / 10;
static bool    v_stream = false;

/* Menu item state tables: two bits per item, (count + 3) / 4 bytes. */
static uint8_t main_states[(6U + 3U) / 4U];
static uint8_t rtc_states[(8U + 3U) / 4U];
static uint8_t set_states[(6U + 3U) / 4U];

static const KK_UI_MenuItem main_items[] = {
    { "\xE5\xBF\x83\xE7\x94\xB5\xE7\x9B\x91\xE6\xB5\x8B", KK_UI_MENU_PAGE,    PAGE_ECG },
    { "\xE4\xBD\x93\xE6\xB8\xA9",     KK_UI_MENU_PAGE,    PAGE_TEMP },
    { "\xE7\x8A\xB6\xE6\x80\x81",     KK_UI_MENU_PAGE,    PAGE_STATUS },
    { "\xE6\x97\xA5\xE6\x9C\x9F\xE6\x97\xB6\xE9\x97\xB4", KK_UI_MENU_PAGE,    PAGE_DATETIME },
    { "\xE8\xAE\xBE\xE7\xBD\xAE",     KK_UI_MENU_PAGE,    PAGE_SETTINGS },
    { "\xE5\x85\xB3\xE4\xBA\x8E",     KK_UI_MENU_PAGE,    PAGE_ABOUT }
};

static const KK_UI_MenuItem rtc_items[] = {
    { "\xE5\xB9\xB4",         KK_UI_MENU_INT,    0U },
    { "\xE6\x9C\x88",         KK_UI_MENU_INT,    1U },
    { "\xE6\x97\xA5",         KK_UI_MENU_INT,    2U },
    { "\xE6\x97\xB6",         KK_UI_MENU_INT,    3U },
    { "\xE5\x88\x86",         KK_UI_MENU_INT,    4U },
    { "\xE7\xA7\x92",         KK_UI_MENU_INT,    5U },
    { "\xE8\xAE\xBE\xE7\xBD\xAE\xE6\x97\xB6\xE9\x97\xB4",   KK_UI_MENU_ACTION, EVT_APPLY_RTC },
    { "\xE8\xAF\xBB\xE5\x8F\x96\xE6\x97\xB6\xE9\x97\xB4",   KK_UI_MENU_ACTION, EVT_READ_RTC }
};

static const KK_UI_MenuItem set_items[] = {
    { "\xE5\xB7\xA5\xE9\xA2\x91\xE9\x99\xB7\xE6\xB3\xA2", KK_UI_MENU_INT,   6U },
    { "\xE5\xBF\x83\xE7\x8E\x87\xE4\xB8\x8B\xE9\x99\x90", KK_UI_MENU_INT,   7U },
    { "\xE5\xBF\x83\xE7\x8E\x87\xE4\xB8\x8A\xE9\x99\x90", KK_UI_MENU_INT,   8U },
    { "\xE4\xBD\x93\xE6\xB8\xA9\xE4\xB8\x8B\xE9\x99\x90", KK_UI_MENU_INT,   9U },
    { "\xE4\xBD\x93\xE6\xB8\xA9\xE4\xB8\x8A\xE9\x99\x90", KK_UI_MENU_INT,  10U },
    { "\xE4\xB8\xB2\xE5\x8F\xA3\xE6\x8E\xA8\xE6\xB5\x81", KK_UI_MENU_BOOL,  0U }
};

static const KK_UI_IntBinding int_bindings[] = {
    { "\xE5\xB9\xB4",       &v_year,        RTC_EPOCH_MIN_YEAR, RTC_EPOCH_MAX_YEAR, 1U, "",      0U },
    { "\xE6\x9C\x88",       &v_month,       1U,   12U,  1U, "",      0U },
    { "\xE6\x97\xA5",       &v_day,         1U,   31U,  1U, "",      0U },
    { "\xE6\x97\xB6",       &v_hour,        0U,   23U,  1U, " \xE6\x97\xB6",    0U },
    { "\xE5\x88\x86",       &v_minute,      0U,   59U,  1U, " \xE5\x88\x86",    0U },
    { "\xE7\xA7\x92",       &v_second,      0U,   59U,  1U, " \xE7\xA7\x92",    0U },
    { "\xE5\xB7\xA5\xE9\xA2\x91\xE9\x99\xB7\xE6\xB3\xA2", &v_notch,       0U,   2U,   1U, " \xE6\xA1\xA3",    0U },
    { "\xE5\xBF\x83\xE7\x8E\x87\xE4\xB8\x8B\xE9\x99\x90", &v_hr_low,      HR_BPM_MIN_VALID, 120U, 1U, " bpm", 0U },
    { "\xE5\xBF\x83\xE7\x8E\x87\xE4\xB8\x8A\xE9\x99\x90", &v_hr_high,     80U, HR_BPM_MAX_VALID, 1U, " bpm", 0U },
    { "\xE4\xBD\x93\xE6\xB8\xA9\xE4\xB8\x8B\xE9\x99\x90", &v_temp_low_dc, 250U, 380U, 5U, "x0.1C", 0U },
    { "\xE4\xBD\x93\xE6\xB8\xA9\xE4\xB8\x8A\xE9\x99\x90", &v_temp_high_dc,350U, 450U, 5U, "x0.1C", 0U }
};

static const KK_UI_BoolBinding bool_bindings[] = {
    { "\xE4\xB8\xB2\xE5\x8F\xA3\xE6\x8E\xA8\xE6\xB5\x81", &v_stream, EVT_STREAM_TOGGLE }
};

/* ------------------------------------------------------------- live text */

/*
 * KK_UI keeps these pointers for the life of the UI, so values are formatted
 * into static buffers rather than rebound. Handing the library a stack or
 * transient string is a guaranteed bug by its own porting rules.
 */
static char s_hr_text[12];
static char s_temp_text[20];
static char s_clock_text[24];
static char s_lead_text[14];
static char s_probe_text[14];
static char s_rec_text[18];
static char s_status_rows[8][24];
static char s_about_mcu[16];
static char s_about_fw[24];
static char s_about_proto[16];

static const KK_UI_InfoRow temp_rows[] = {
    { "\xE5\xBF\x83\xE7\x8E\x87", s_hr_text },
    { "\xE5\xAF\xBC\xE8\x81\x94", s_lead_text },
    { "\xE4\xBD\x93\xE6\xB8\xA9", s_temp_text },
    { "\xE6\x8E\xA2\xE5\xA4\xB4", s_probe_text },
    { "\xE6\x97\xB6\xE9\x92\x9F", s_clock_text },
    { "\xE9\x87\x87\xE6\xA0\xB7", s_rec_text }
};

static const KK_UI_InfoRow status_rows[] = {
    { "\xE5\xB1\x8F\xE5\xB9\x95",   s_status_rows[0] },
    { "\xE9\x87\x87\xE9\x9B\x86",   s_status_rows[1] },
    { "\xE6\x97\xB6\xE9\x92\x9F",   s_status_rows[2] },
    { "\xE4\xB8\xB2\xE5\x8F\xA3",   s_status_rows[3] },
    { "\xE5\xBF\x83\xE7\x94\xB5",   s_status_rows[4] },
    { "\xE6\xB8\xA9\xE5\xBA\xA6",   s_status_rows[5] },
    { "\xE4\xB8\xA2\xE5\x9D\x97",   s_status_rows[6] },
    { "\xE6\xA0\xA1\xE9\xAA\x8C\xE9\x94\x99", s_status_rows[7] }
};

static const KK_UI_InfoRow about_rows[] = {
    { "\xE5\x90\x8D\xE7\xA7\xB0",   (const char *)"HHBTM" },
    { "\xE5\x8D\x95\xE7\x89\x87\xE6\x9C\xBA", s_about_mcu },
    { "\xE5\x9B\xBA\xE4\xBB\xB6",   s_about_fw },
    { "\xE5\x8D\x8F\xE8\xAE\xAE",   s_about_proto },
    { "\xE5\xAE\x89\xE5\x85\xA8",   (const char *)"\xE4\xBB\x85\xE4\xBE\x9B\xE5\xAD\xA6\xE4\xB9\xA0" }
};

static const KK_UI_MenuPage menu_pages[] = {
    { "\xE4\xB8\xBB\xE8\x8F\x9C\xE5\x8D\x95",   main_items, main_states, 6U },
    { "\xE6\x97\xA5\xE6\x9C\x9F\xE6\x97\xB6\xE9\x97\xB4", rtc_items,  rtc_states,  8U },
    { "\xE8\xAE\xBE\xE7\xBD\xAE",     set_items,  set_states,  6U }
};

static const KK_UI_InfoPage info_pages[] = {
    { "\xE7\x9B\x91\xE6\xB5\x8B", temp_rows,   (uint16_t)(sizeof(temp_rows) / sizeof(temp_rows[0])) },
    { "\xE8\xAF\x8A\xE6\x96\xAD", status_rows, (uint16_t)(sizeof(status_rows) / sizeof(status_rows[0])) },
    { "\xE5\x85\xB3\xE4\xBA\x8E", about_rows,  (uint16_t)(sizeof(about_rows) / sizeof(about_rows[0])) }
};

/*
 * The application description, at file scope on purpose.
 *
 * KK_UI_Init() stores the pointer it is given and reads this struct - routes,
 * page tables, strings, fonts, binding descriptors - on every frame for the rest
 * of the run. It does not copy it. So the object has to outlive the interface,
 * which a local inside ui_app_init() does not: the frozen firmware passed exactly
 * such a local, and after that function returned the library was describing the UI
 * out of a dead stack frame. Validation still passed, because it happens while the
 * local is alive, so every layer reported OK and the panel stayed black. Found on
 * real hardware on 2026-09-19; see docs/KK_UI_NOTES.md.
 *
 * const is correct and does not constrain the state: the binding members are
 * pointers to the mutable statics above, and the descriptor itself never changes.
 * Home pages and confirm dialogs are absent, so those pairs stay NULL and zero -
 * but every font and text pointer still has to be non-NULL, because
 * kk_ui_valid_texts() checks all nine of them regardless of which templates are
 * enabled.
 */
static const KK_UI_App s_ui_app = {
    .root_page = PAGE_HOME,

    .routes = routes,
    .route_count = (uint16_t)(sizeof(routes) / sizeof(routes[0])),

    .home_pages = NULL,
    .home_page_count = 0U,

    .menu_pages = menu_pages,
    .menu_page_count = (uint16_t)(sizeof(menu_pages) / sizeof(menu_pages[0])),

    .info_pages = info_pages,
    .info_page_count = (uint16_t)(sizeof(info_pages) / sizeof(info_pages[0])),

    .custom_page_count = 2U,

    .int_bindings = int_bindings,
    .int_binding_count = (uint16_t)(sizeof(int_bindings) / sizeof(int_bindings[0])),

    .bool_bindings = bool_bindings,
    .bool_binding_count = (uint16_t)(sizeof(bool_bindings) / sizeof(bool_bindings[0])),

    .confirm_descs = NULL,
    .confirm_desc_count = 0U,

    .fonts = {
        /* Three slots, one table: hierarchy comes from layout rather than from a
         * second typeface, because every extra font is real Flash on a 64 KB part. */
        .home_font = ui_font_body,
        .title_font = ui_font_body,
        .body_font = ui_font_body
    },

    .texts = {
        .return_text = "\xE8\xBF\x94\xE5\x9B\x9E",
        .cancel_text = "\xE5\x8F\x96\xE6\xB6\x88",
        .confirm_text = "\xE7\xA1\xAE\xE5\xAE\x9A",
        .on_text = "\xE5\xBC\x80",
        .off_text = "\xE5\x85\xB3",
        .message_title = "\xE6\x8F\x90\xE7\xA4\xBA"
    }
};

/* ------------------------------------------------------------ ECG trace */

/*
 * Each column holds the min and max of the samples that fell into it, so a QRS
 * narrower than the column still paints instead of falling between samples.
 * Two int16 per column times 128 columns = 512 bytes, whatever the time base.
 */
static int16_t  s_col_min[WAVE_COLUMNS];
static int16_t  s_col_max[WAVE_COLUMNS];
static uint16_t s_col_next;
static int16_t  s_run_min;
static int16_t  s_run_max;
static uint16_t s_run_count;
static uint32_t s_wave_samples;

/* Time bases of the trace (UP = zoom in, DOWN = zoom out), index 0 = 10 s. */
static const uint16_t s_time_base_col_samples[WAVE_TIME_BASE_COUNT] = {
    78U, 39U, 16U, 8U
};
static const char *const s_time_base_label[WAVE_TIME_BASE_COUNT] = {
    "10s", "5s", "2s", "1s"
};
static uint8_t  s_time_base = WAVE_TIME_BASE_DEFAULT;
static uint16_t s_col_target = 78U;
static bool     s_sampling_was;
static KK_UI_PageId s_current_page = PAGE_HOME;
static bool     s_display_present;

static void waveform_reset(void)
{
    for (uint16_t i = 0U; i < WAVE_COLUMNS; i++) {
        s_col_min[i] = 0;
        s_col_max[i] = 0;
    }
    s_col_next = 0U;
    s_run_min = 0;
    s_run_max = 0;
    s_run_count = 0U;
    s_wave_samples = 0U;
    s_col_target = s_time_base_col_samples[s_time_base];
}

void ui_app_push_waveform(int16_t display_value, uint32_t sample_index)
{
    (void)sample_index;

    if (s_run_count == 0U) {
        s_run_min = display_value;
        s_run_max = display_value;
    } else {
        if (display_value < s_run_min) { s_run_min = display_value; }
        if (display_value > s_run_max) { s_run_max = display_value; }
    }
    if (++s_run_count < s_col_target) {
        return;
    }
    s_run_count = 0U;

    s_col_min[s_col_next] = s_run_min;
    s_col_max[s_col_next] = s_run_max;
    s_col_next++;
    if (s_col_next >= WAVE_COLUMNS) {
        s_col_next = 0U;
    }
    s_wave_samples++;
}

bool ui_app_on_ecg_page(void)
{
    return s_current_page == PAGE_ECG;
}

void ui_app_goto_ecg(void)
{
    /* Navigation belongs to KK_UI. The application only asks for a repaint and
     * never clears or submits a frame itself, which is the rule that keeps the
     * double-buffered flush consistent with the library's own state machine. */
    KK_UI_Invalidate();
}

bool ui_app_display_present(void)
{
    return s_display_present;
}

/* ------------------------------------------------------------ text build */

/*
 * The lead verdict worded once, for every screen that shows it (the HOME
 * dashboard's LEAD row and the MONITOR page's Lead row), so the two can never
 * disagree about the same state. Distinguishes "wiring not confirmed",
 * "reconnecting", the two lead-off directions and "signal poor" from the richer
 * internal state, so the panel never dresses an unverified wiring up as
 * CONNECTED.
 */
/* Heart-rate verdict word, shared by the HOME dashboard and the ECG page's
 * heart-rate box so the two screens never disagree. */
static const char *format_hr_state_word(const diagnostics_t *d)
{
    if ((hr_state_t)d->hr_state == HR_HIGH) {
        return "\xE5\x81\x8F\xE9\xAB\x98";     /* high */
    }
    if ((hr_state_t)d->hr_state == HR_LOW) {
        return "\xE5\x81\x8F\xE4\xBD\x8E";     /* low */
    }
    return "\xE6\xAD\xA3\xE5\xB8\xB8";         /* normal */
}

/* Both an unplugged probe (PA1 pulled to ~3.3 V, measured 4066 codes) and a
 * shorted one latch the same TEMP_PROBE_FAULT state. The course checks the
 * wording for "pull the probe": the open case says "detached", everything
 * else says "fault". The open threshold is the same 3950 the temperature
 * service uses for the out-of-band gate. */
static bool probe_open_fault(const diagnostics_t *d)
{
    return ((temp_state_t)d->temp_state == TEMP_PROBE_FAULT)
        && (d->temp_raw >= TEMP_ADC_OPEN_THRESHOLD);
}

static const char *probe_fault_word(const diagnostics_t *d)
{
    return probe_open_fault(d) ? "\xE8\x84\xB1\xE8\x90\xBD"       /* detached */
                               : "\xE6\x95\x85\xE9\x9A\x9C";      /* fault */
}

static void format_lead_verdict(char *buf, size_t cap, const diagnostics_t *d)
{
    switch ((lead_internal_t)d->lead_internal) {
    case LEAD_INT_CONNECTED:
        (void)snprintf(buf, cap, "\xE6\xAD\xA3\xE5\xB8\xB8");
        break;
    case LEAD_INT_DISCONNECTED:
        if ((d->lead_raw & 0x03U) == 0x03U) {
            (void)snprintf(buf, cap, "LO+/- OFF");
        } else if ((d->lead_raw & 0x01U) != 0U) {
            (void)snprintf(buf, cap, "LO+ OFF");
        } else if ((d->lead_raw & 0x02U) != 0U) {
            (void)snprintf(buf, cap, "LO- OFF");
        } else {
            (void)snprintf(buf, cap, "\xE8\x84\xB1\xE8\x90\xBD");
        }
        break;
    case LEAD_INT_RECONNECT_WAIT:
        (void)snprintf(buf, cap, "\xE9\x87\x8D\xE8\xBF\x9E");
        break;
    case LEAD_INT_SIGNAL_POOR:
        (void)snprintf(buf, cap, "\xE4\xBF\xA1\xE5\x8F\xB7\xE5\xB7\xAE");
        break;
    case LEAD_INT_UNVERIFIED:
    default:
        (void)snprintf(buf, cap, "\xE6\x9C\xAA\xE9\xAA\x8C\xE8\xAF\x81");
        break;
    }
}

/* Worded once for the HOME dashboard and the MONITOR page, so the two screens
 * cannot disagree. A probe fault never renders as a number; before the
 * out-of-band gate in temperature.c a shorted probe reached the panel as a
 * valid 45.0 C for one window because the NTC model clamps low codes to the
 * table top. */
static void format_temp_text(char *buf, size_t cap, const diagnostics_t *d)
{
    if (d->temp_valid) {
        int32_t c = d->temp_centi;
        int32_t a = (c < 0) ? -c : c;
        (void)snprintf(buf, cap, "%d.%d\xE2\x84\x83",
                       (int)(c / 100), (int)((a / 10) % 10));
    } else if ((temp_state_t)d->temp_state == TEMP_PROBE_FAULT) {
        const char *word = probe_fault_word(d);
        (void)snprintf(buf, cap, "\xE6\x8E\xA2\xE5\xA4\xB4%s", word);
    } else if (d->temp_uncalibrated) {
        (void)snprintf(buf, cap, "\xE6\x9C\xAA\xE6\xA0\xA1\xE5\x87\x86");
    } else {
        (void)snprintf(buf, cap, "\xE6\x97\xA0\xE6\x95\xB0\xE6\x8D\xAE");
    }
}

static void format_monitor_lines(void)
{
    const diagnostics_t *d = diagnostics();
    rtc_datetime_t dt;

    if (d->hr_valid) {
        (void)snprintf(s_hr_text, sizeof(s_hr_text), "%u bpm", (unsigned)d->hr_bpm);
    } else {
        (void)snprintf(s_hr_text, sizeof(s_hr_text), "-- bpm");
    }

    format_temp_text(s_temp_text, sizeof(s_temp_text), d);

    format_lead_verdict(s_lead_text, sizeof(s_lead_text), d);

    if ((temp_state_t)d->temp_state == TEMP_PROBE_FAULT) {
        (void)snprintf(s_probe_text, sizeof(s_probe_text), "%s", probe_fault_word(d));
    } else if (d->temp_uncalibrated) {
        (void)snprintf(s_probe_text, sizeof(s_probe_text), "\xE6\x9C\xAA\xE6\xA0\xA1\xE5\x87\x86");
    } else if (d->temp_valid) {
        (void)snprintf(s_probe_text, sizeof(s_probe_text), "\xE6\xAD\xA3\xE5\xB8\xB8");
    } else {
        (void)snprintf(s_probe_text, sizeof(s_probe_text), "\xE6\x97\xA0\xE6\x95\xB0\xE6\x8D\xAE");
    }

    if (d->rtc_unavailable) {
        (void)snprintf(s_clock_text, sizeof(s_clock_text), "\xE6\x97\xA0\xE6\x97\xB6\xE9\x92\x9F");
    } else if (!d->rtc_valid) {
        (void)snprintf(s_clock_text, sizeof(s_clock_text), "\xE6\x9C\xAA\xE8\xAE\xBE\xE7\xBD\xAE");
    } else {
        rtc_service_get_datetime(&dt);
        (void)snprintf(s_clock_text, sizeof(s_clock_text),
                       "%02u-%02u %02u:%02u:%02u",
                       (unsigned)dt.month, (unsigned)dt.day,
                       (unsigned)dt.hour, (unsigned)dt.minute, (unsigned)dt.second);
    }

    if (d->recording) {
        (void)snprintf(s_rec_text, sizeof(s_rec_text), "\xE9\x87\x87\xE6\xA0\xB7\xE4\xB8\xAD %02u:%02u",
                       (unsigned)(d->session_seconds / 60U),
                       (unsigned)(d->session_seconds % 60U));
    } else {
        (void)snprintf(s_rec_text, sizeof(s_rec_text), "\xE6\x9C\xAA\xE9\x87\x87\xE6\xA0\xB7");
    }
}

static void format_status_lines(void)
{
    const diagnostics_t *d = diagnostics();

    if (d->oled_present) {
        (void)snprintf(s_status_rows[0], sizeof(s_status_rows[0]), "\xE6\xAD\xA3\xE5\xB8\xB8 0x%02X",
                       (unsigned)d->oled_address);
    } else {
        (void)snprintf(s_status_rows[0], sizeof(s_status_rows[0]), "\xE6\x9C\xAA\xE6\xA3\x80\xE6\xB5\x8B");
    }
    (void)snprintf(s_status_rows[1], sizeof(s_status_rows[1]),
                   d->adc_calibrated ? (d->adc_running ? "\xE8\xBF\x90\xE8\xA1\x8C" : "\xE5\x81\x9C\xE6\xAD\xA2") : "\xE6\x9C\xAA\xE6\xA0\xA1\xE5\x87\x86");
    (void)snprintf(s_status_rows[2], sizeof(s_status_rows[2]),
                   d->rtc_valid ? "\xE5\xB7\xB2\xE8\xAE\xBE\xE7\xBD\xAE"
                   : (d->rtc_unavailable ? "\xE6\x97\xA0\xE6\x97\xB6\xE9\x92\x9F" : "\xE6\x9C\xAA\xE8\xAE\xBE\xE7\xBD\xAE"));
    (void)snprintf(s_status_rows[3], sizeof(s_status_rows[3]),
                   "%lu/%lu", (unsigned long)d->uart_tx_packets,
                   (unsigned long)d->uart_rx_packets);
    (void)snprintf(s_status_rows[4], sizeof(s_status_rows[4]),
                   "%lu", (unsigned long)d->ecg_samples);
    if (d->temp_valid) {
        (void)snprintf(s_status_rows[5], sizeof(s_status_rows[5]), "\xE6\xAD\xA3\xE5\xB8\xB8");
    } else if ((temp_state_t)d->temp_state == TEMP_PROBE_FAULT) {
        (void)snprintf(s_status_rows[5], sizeof(s_status_rows[5]), "%s", probe_fault_word(d));
    } else if (d->temp_uncalibrated) {
        (void)snprintf(s_status_rows[5], sizeof(s_status_rows[5]), "\xE6\x9C\xAA\xE6\xA0\xA1\xE5\x87\x86");
    } else {
        (void)snprintf(s_status_rows[5], sizeof(s_status_rows[5]), "\xE6\x97\xA0\xE6\x95\xB0\xE6\x8D\xAE");
    }
    (void)snprintf(s_status_rows[6], sizeof(s_status_rows[6]),
                   "%lu \xE5\x9D\x97", (unsigned long)d->dma_dropped);
    (void)snprintf(s_status_rows[7], sizeof(s_status_rows[7]),
                   "%lu", (unsigned long)d->uart_crc_errors);

    (void)snprintf(s_about_mcu, sizeof(s_about_mcu), "STM32F103C8");
    (void)snprintf(s_about_fw, sizeof(s_about_fw), "%u.%u.%u",
                   (unsigned)FW_VERSION_MAJOR, (unsigned)FW_VERSION_MINOR,
                   (unsigned)FW_VERSION_PATCH);
    (void)snprintf(s_about_proto, sizeof(s_about_proto), "v%u",
                   (unsigned)PROTOCOL_VERSION);
}

/* --------------------------------------------------------- custom page */

/*
 * Chinese status wording for the two custom pages (HOME dashboard and ECG
 * monitor). The 12x12 Hanzi come from the OFL subset in ui_fonts.c; mixed lines
 * are plain UTF-8 strings and the decoder advances 12 px per Hanzi / 6 px per
 * ASCII glyph. The menus/info pages stay English: KK_UI's built-in row height
 * is 10 px, which a 12 px glyph would overflow.
 */

static void format_zh_lead(char *buf, size_t cap, const diagnostics_t *d)
{
    /* Raw lead inputs first: a just-detached electrode must say detached at once,
     * before the 30 ms debounce turns the internal state into DISCONNECTED.
     * Which side: AD8232 LO+ (lead_raw bit0) monitors IA+, wired to the LA
     * (left-arm) electrode; LO- (bit1) monitors IA-, wired to RA (right-arm).
     * The RL right-leg drive electrode has no lead-off output and is not
     * claimed here. If the harness is ever wired the other way round, swap
     * the two side literals below. */
    {
        uint8_t raw = (uint8_t)(d->lead_raw & 0x03U);
        if (raw == 0x03U) {
            (void)snprintf(buf, cap, "\xE5\xB7\xA6\xE5\x8F\xB3\xE5\x9D\x87\xE8\x84\xB1\xE8\x90\xBD");
            return;
        }
        if ((raw & 0x01U) != 0U) {
            (void)snprintf(buf, cap, "\xE5\xB7\xA6\xE5\xAF\xBC\xE8\x81\x94\xE8\x84\xB1\xE8\x90\xBD");
            return;
        }
        if ((raw & 0x02U) != 0U) {
            (void)snprintf(buf, cap, "\xE5\x8F\xB3\xE5\xAF\xBC\xE8\x81\x94\xE8\x84\xB1\xE8\x90\xBD");
            return;
        }
    }
    switch ((lead_internal_t)d->lead_internal) {
    case LEAD_INT_CONNECTED:
        (void)snprintf(buf, cap, "\xE5\xAF\xBC\xE8\x81\x94\xE6\xAD\xA3\xE5\xB8\xB8");
        break;
    case LEAD_INT_SIGNAL_POOR:
        (void)snprintf(buf, cap, "\xE5\xAF\xBC\xE8\x81\x94\xE4\xBF\xA1\xE5\x8F\xB7\xE5\xB7\xAE");
        break;
    default:
        (void)snprintf(buf, cap, "\xE5\xAF\xBC\xE8\x81\x94 --");
        break;
    }
}

static void draw_centered_text(int16_t x_offset, int16_t y, const char *text)
{
    uint16_t w = OLED_GetUTF8Width(text);
    int16_t x = (int16_t)((128 - (int32_t)w) / 2);

    if (x < 0) {
        x = 0;
    }
    (void)OLED_DrawUTF8((int16_t)(x + x_offset), y, text);
}

static void home_dashboard_draw(int16_t x_offset,
                                int16_t clip_x, uint16_t clip_width)
{
    const diagnostics_t *d = diagnostics();
    char time_buf[24];
    char hr_buf[32];
    char temp_buf[40];
    char lead_buf[24];
    char line4[48];
    char hint_buf[48];

    (void)OLED_SetFont(ui_font_body);
    (void)OLED_SetDrawMode(OLED_DRAW_SET);
    OLED_SetClipWindow(clip_x, 0, clip_width, 64U);

    /* Line 1 (y=1): date + wall clock with seconds, 19 ASCII chars = 113 px.
     * A missing crystal or an unset clock shows a placeholder, never a date
     * derived from a zero epoch. */
    if (d->rtc_unavailable) {
        (void)snprintf(time_buf, sizeof(time_buf), "\xE6\x97\xA0\xE6\x97\xB6\xE9\x92\x9F");
    } else if (!d->rtc_valid) {
        (void)snprintf(time_buf, sizeof(time_buf), "----/--/-- --:--:--");
    } else {
        rtc_datetime_t dt;
        rtc_service_get_datetime(&dt);
        (void)snprintf(time_buf, sizeof(time_buf),
                       "%04u-%02u-%02u %02u:%02u:%02u",
                       (unsigned)dt.year, (unsigned)dt.month, (unsigned)dt.day,
                       (unsigned)dt.hour, (unsigned)dt.minute, (unsigned)dt.second);
    }

    /* Line 2 (y=10): heart rate + value + normal/high/low when valid. */
    if (d->hr_valid) {
        (void)snprintf(hr_buf, sizeof(hr_buf), "\xE5\xBF\x83\xE7\x8E\x87 %u %s",
                       (unsigned)d->hr_bpm, format_hr_state_word(d));
    } else {
        (void)snprintf(hr_buf, sizeof(hr_buf), "\xE5\xBF\x83\xE7\x8E\x87 --");
    }

    /* Line 3 (y=23): body temp + value + normal/high/low; a probe fault says so
     * instead of showing a number (never a clamped HIGH band). */
    if (d->temp_valid) {
        const char *word = "\xE6\xAD\xA3\xE5\xB8\xB8";
        int32_t c = d->temp_centi;
        int32_t a = (c < 0) ? -c : c;
        if ((temp_state_t)d->temp_state == TEMP_HIGH) {
            word = "\xE5\x81\x8F\xE9\xAB\x98";
        } else if ((temp_state_t)d->temp_state == TEMP_LOW) {
            word = "\xE5\x81\x8F\xE4\xBD\x8E";
        }
        (void)snprintf(temp_buf, sizeof(temp_buf), "\xE4\xBD\x93\xE6\xB8\xA9 %d.%d\xE2\x84\x83 %s",
                       (int)(c / 100), (int)((a / 10) % 10), word);
    } else if ((temp_state_t)d->temp_state == TEMP_PROBE_FAULT) {
        (void)snprintf(temp_buf, sizeof(temp_buf), "\xE4\xBD\x93\xE6\xB8\xA9 -- \xE6\x8E\xA2\xE5\xA4\xB4%s",
                       probe_fault_word(d));
    } else {
        (void)snprintf(temp_buf, sizeof(temp_buf), "\xE4\xBD\x93\xE6\xB8\xA9 --");
    }

    /* Line 4 (y=36): lead verdict + probe verdict, both in words. */
    format_zh_lead(lead_buf, sizeof(lead_buf), d);
    {
        const char *probe_word;
        if (d->temp_valid) {
            probe_word = "\xE6\xAD\xA3\xE5\xB8\xB8";
        } else if ((temp_state_t)d->temp_state == TEMP_PROBE_FAULT) {
            probe_word = probe_fault_word(d);
        } else {
            probe_word = "--";
        }
        (void)snprintf(line4, sizeof(line4), "%s \xE6\x8E\xA2\xE5\xA4\xB4 %s", lead_buf, probe_word);
    }

    /* Line 5 (y=49): the long-press gesture, with the session timer while
     * sampling. OK still opens the menu from HOME (short press). */
    if (App_Sampling()) {
        uint32_t sec = d->session_seconds;
        (void)snprintf(hint_buf, sizeof(hint_buf), "\xE9\x95\xBF\xE6\x8C\x89OK\xE5\x81\x9C\xE6\xAD\xA2 %02u:%02u",
                       (unsigned)(sec / 60U), (unsigned)(sec % 60U));
    } else {
        (void)snprintf(hint_buf, sizeof(hint_buf), "\xE9\x95\xBF\xE6\x8C\x89OK\xE5\x90\xAF\xE5\x8A\xA8");
    }

    /* 5 rows: ASCII time at y=1 (rows 2..8), then four 12 px Hanzi rows at
     * 13 px pitch (rows 11..61); every row fits the 64 px panel. */
    draw_centered_text(x_offset, 1, time_buf);
    draw_centered_text(x_offset, 10, hr_buf);
    draw_centered_text(x_offset, 23, temp_buf);
    draw_centered_text(x_offset, 36, line4);
    draw_centered_text(x_offset, 49, hint_buf);

    OLED_ResetClipWindow();
}

void KK_UI_CustomOnEnter(KK_UI_PageId page)
{
    s_current_page = page;
    if (page == PAGE_ECG) {
        waveform_reset();
    }
}

void KK_UI_CustomOnLeave(KK_UI_PageId page)
{
    /* KK_UI calls this when the slide transition finishes, with the OUTGOING
     * page id. Clearing unconditionally broke a direct CUSTOM -> CUSTOM move
     * (HOME -> ECG): OnEnter(ECG) had already set s_current_page = PAGE_ECG, and
     * the delayed OnLeave(HOME) then wiped it to NONE, so ui_app_on_ecg_page()
     * went false and the ECG page's long-press sampling toggle stopped seeing
     * the page. Only clear when the page actually being left is the current one.
     */
    if (page == s_current_page) {
        s_current_page = PAGE_NONE;
    }
}

void KK_UI_CustomOnInput(KK_UI_PageId page, KK_UI_InputEvent event)
{
    /* ECG page: UP/DOWN choose the trace time base (10 s default, then 5/2/1 s)
     * so the full 10 s record and a zoomed view of one complex are both one key
     * away. A short OK deliberately does nothing: sampling is toggled by a LONG
     * press of OK from ui_app_update()'s own hold timer. */
    if (page == PAGE_ECG && event.source == KK_UI_INPUT_PRESS
        && (event.action == KK_UI_INPUT_UP || event.action == KK_UI_INPUT_DOWN)) {
        uint8_t next = s_time_base;

        if (event.action == KK_UI_INPUT_UP) {
            if ((uint16_t)next + 1U < WAVE_TIME_BASE_COUNT) {
                next++;
            }
        } else {
            if (next > 0U) {
                next--;
            }
        }
        if (next != s_time_base) {
            s_time_base = next;
            waveform_reset();
            KK_UI_Invalidate();
        }
        return;
    }
    if (event.action != KK_UI_INPUT_OK || event.source != KK_UI_INPUT_PRESS) {
        return;
    }
    if (page == PAGE_ECG) {
        /* The ECG page's action is a LONG press of OK; KK_UI only reports key
         * presses, so sampling is toggled from ui_app_update()'s own hold timer.
         * A short press here deliberately does nothing. */
        return;
    }
    if (page == PAGE_HOME) {
        /* HOME also uses OK for two gestures: a short press opens the main menu
         * and a long press toggles sampling (the bottom line says so). Because
         * KK_UI fires the OK press on the press edge, deciding here would open
         * the menu before the hold could be measured. ui_app_update() therefore
         * resolves HOME's OK on release: short -> menu, long -> sampling. */
        return;
    }
}

bool KK_UI_CustomOnTick(KK_UI_PageId page, uint32_t now_ms)
{
    (void)now_ms;
    /* Redraw the trace at the cadence KK_UI already uses for frames. Nothing
     * here may block: this runs on the same path as the display flush. */
    /* Redraw once the first column of the chosen time base is complete (78
     * samples = 78 ms at the 10 s base), then every frame while new columns
     * keep arriving. */
    return (page == PAGE_ECG) && (s_wave_samples >= 1U);
}

void KK_UI_CustomOnDraw(KK_UI_PageId page, int16_t x_offset,
                        int16_t clip_x, uint16_t clip_width)
{
    const diagnostics_t *d = diagnostics();

    if (page == PAGE_HOME) {
        home_dashboard_draw(x_offset, clip_x, clip_width);
        return;
    }

    if (page != PAGE_ECG) {
        return;
    }

    int16_t mid = (int16_t)((WAVE_TOP_ROW + WAVE_BOTTOM_ROW) / 2U);

    (void)OLED_SetFont(ui_font_body);
    (void)OLED_SetDrawMode(OLED_DRAW_SET);
    OLED_SetClipWindow(clip_x, 0, clip_width, 64U);

    /* Top band (y 0..13): the ECG label + the trace time base on the left
     * (x 2..45), dedicated HR box on the right (x 48..127, 80x14, 78 px inner).
     * The HR text carries the verdict word too (HR, value, normal/high/low);
     * the widest case, three digits + a two-Hanzi verdict, is exactly 78 px. The
     * 12x12 Hanzi at y=0 occupy rows 1..12, inside the frame rows 0..13. */
    (void)OLED_DrawUTF8((int16_t)(2 + x_offset), 0, "\xE5\xBF\x83\xE7\x94\xB5");
    (void)OLED_DrawUTF8((int16_t)(28 + x_offset), 4, s_time_base_label[s_time_base]);
    OLED_DrawFrame((int16_t)(48 + x_offset), 0, 80U, 14U);
    {
        char hr_text[40];
        uint16_t w;
        int16_t hx;

        if (d->hr_valid) {
            (void)snprintf(hr_text, sizeof(hr_text), "\xE5\xBF\x83\xE7\x8E\x87%u %s",
                           (unsigned)d->hr_bpm, format_hr_state_word(d));
        } else {
            (void)snprintf(hr_text, sizeof(hr_text), "\xE5\xBF\x83\xE7\x8E\x87 --");
        }
        w = OLED_GetUTF8Width(hr_text);
        hx = (int16_t)(49 + ((int32_t)78 - (int32_t)w) / 2);
        if (hx < (int16_t)49) {
            hx = 49;
        }
        (void)OLED_DrawUTF8((int16_t)(hx + x_offset), 0, hr_text);
    }

    /* One vertical segment per column: min/max decimation, so a narrow QRS
     * cannot be averaged away between columns. */
    for (uint16_t col = 0U; col < WAVE_COLUMNS; col++) {
        int16_t lo = s_col_min[col];
        int16_t hi = s_col_max[col];
        int16_t y0;
        int16_t y1;
        int16_t x;

        if (lo == 0 && hi == 0) {
            continue;
        }
        if (lo > hi) {
            int16_t t = lo; lo = hi; hi = t;
        }
        /* The display path is signed about a mid-rail baseline. Scale into the
         * trace box and clamp, so a saturating input cannot flood the panel. */
        y0 = (int16_t)(mid - ((hi * 3) >> 4));
        y1 = (int16_t)(mid - ((lo * 3) >> 4));
        if (y0 < (int16_t)(mid - WAVE_MAX_DEVIATION_ROWS)) {
            y0 = (int16_t)(mid - WAVE_MAX_DEVIATION_ROWS);
        }
        if (y1 > (int16_t)(mid + WAVE_MAX_DEVIATION_ROWS)) {
            y1 = (int16_t)(mid + WAVE_MAX_DEVIATION_ROWS);
        }
        if (y0 < WAVE_TOP_ROW) { y0 = WAVE_TOP_ROW; }
        if (y1 > WAVE_BOTTOM_ROW) { y1 = WAVE_BOTTOM_ROW; }
        if (y0 > y1) {
            int16_t t = y0; y0 = y1; y1 = t;
        }

        x = (int16_t)(col + x_offset);
        if (y0 == y1) {
            OLED_DrawPixel(x, y0);
        } else {
            OLED_DrawVLine(x, y0, (uint16_t)(y1 - y0 + 1));
        }
    }

    /* Bottom band (y 50..62): gesture hint on the left, lead verdict on the
     * right. A detached electrode says lead-off right here (the point the
     * course test pulls an electrode while the ECG page is on screen). */
    {
        char lead_buf[24];
        const char *hint = App_Sampling() ? "\xE9\x95\xBF\xE6\x8C\x89OK\xE5\x81\x9C\xE6\xAD\xA2" : "\xE9\x95\xBF\xE6\x8C\x89OK\xE5\x90\xAF\xE5\x8A\xA8";
        uint16_t w;

        (void)OLED_DrawUTF8((int16_t)(2 + x_offset), 50, hint);
        format_zh_lead(lead_buf, sizeof(lead_buf), d);
        w = OLED_GetUTF8Width(lead_buf);
        {
            int16_t lx = (int16_t)(128 - (int32_t)w - 2);
            if (lx < 66) {
                lx = 66;   /* never collide with the 60 px hint */
            }
            (void)OLED_DrawUTF8((int16_t)(lx + x_offset), 50, lead_buf);
        }
    }

    OLED_ResetClipWindow();
}

/* ---------------------------------------------------------------- init */

static void seed_from_rtc(void)
{
    rtc_datetime_t dt;

    rtc_service_get_datetime(&dt);
    v_year = (int32_t)dt.year;
    v_month = (int32_t)dt.month;
    v_day = (int32_t)dt.day;
    v_hour = (int32_t)dt.hour;
    v_minute = (int32_t)dt.minute;
    v_second = (int32_t)dt.second;

    /* KK_UI_Init fails if a bound value is outside its interval, so the seed is
     * clamped into the declared ranges rather than trusted from the clock. */
    if (v_year < (int32_t)RTC_EPOCH_MIN_YEAR || v_year > (int32_t)RTC_EPOCH_MAX_YEAR) {
        v_year = 2026;
    }
    if (v_month < 1 || v_month > 12) { v_month = 1; }
    if (v_day < 1 || v_day > 31) { v_day = 1; }
}

void ui_app_init(void)
{
    KK_UI_Status st;
    OLED_Status ost;

    memset(main_states, 0, sizeof(main_states));
    memset(rtc_states, 0, sizeof(rtc_states));
    memset(set_states, 0, sizeof(set_states));
    s_time_base = WAVE_TIME_BASE_DEFAULT;
    s_sampling_was = false;
    waveform_reset();
    seed_from_rtc();
    (void)snprintf(s_hr_text, sizeof(s_hr_text), "-- bpm");
    (void)snprintf(s_temp_text, sizeof(s_temp_text), "--.- C");
    (void)snprintf(s_lead_text, sizeof(s_lead_text), "\xE6\x9C\xAA\xE9\xAA\x8C\xE8\xAF\x81");
    (void)snprintf(s_probe_text, sizeof(s_probe_text), "\xE6\x9C\xAA\xE6\xA0\xA1\xE5\x87\x86");
    (void)snprintf(s_clock_text, sizeof(s_clock_text), "--");
    (void)snprintf(s_rec_text, sizeof(s_rec_text), "\xE6\x9C\xAA\xE9\x87\x87\xE6\xA0\xB7");
    format_status_lines();

    /* The application owns power-on display init; KK_UI never calls OLED_Init.
     * A panel that is not there must not stop anything else. */
    ost = OLED_Init();
    s_display_present = (ost == OLED_OK);
    diagnostics()->oled_present = s_display_present;
    diagnostics()->oled_address = oled_bus_address_7bit();

    st = KK_UI_Init(&s_ui_app);
    if (st != KK_UI_OK) {
        /* A rejected description means these tables disagree with the library.
         * Recorded rather than trapped: monitoring and the PC link both work with
         * no display, and bricking the device over a UI table would be worse. */
        s_display_present = false;
        diagnostics()->oled_present = false;
        diagnostics_note_error((uint8_t)st);
    }
}

/* ------------------------------------------------------------- per frame */

static void apply_event(KK_UI_EventId id)
{
    switch (id) {
    case EVT_APPLY_RTC: {
        rtc_datetime_t dt;

        memset(&dt, 0, sizeof(dt));
        dt.year = (uint16_t)v_year;
        dt.month = (uint8_t)v_month;
        dt.day = (uint8_t)v_day;
        dt.hour = (uint8_t)v_hour;
        dt.minute = (uint8_t)v_minute;
        dt.second = (uint8_t)v_second;
        if (!rtc_service_set_datetime(&dt)) {
            (void)KK_UI_ShowToast("\xE6\x97\xA0\xE6\x95\x88\xE6\x97\xA5\xE6\x9C\x9F", 0U);
        } else {
            (void)KK_UI_ShowToast("\xE6\x97\xB6\xE9\x97\xB4\xE5\xB7\xB2\xE8\xAE\xBE\xE7\xBD\xAE", 0U);
        }
        break;
    }
    case EVT_READ_RTC:
        seed_from_rtc();
        (void)KK_UI_ShowToast("\xE5\xB7\xB2\xE8\xAF\xBB\xE5\x8F\x96\xE6\x97\xB6\xE9\x92\x9F", 0U);
        break;
    case EVT_STREAM_TOGGLE:
        /* By the time this event is polled, KK_UI has already written the new
         * value through the binding, so v_stream is the request, not the old
         * state. protocol_service owns streaming; this switch and the PC's
         * START/STOP commands are two front doors to the one boolean. */
        protocol_service_set_streaming(v_stream);
        (void)KK_UI_ShowToast(v_stream ? "\xE6\x8E\xA8\xE6\xB5\x81\xE5\xB7\xB2\xE5\xBC\x80" : "\xE6\x8E\xA8\xE6\xB5\x81\xE5\xB7\xB2\xE5\x85\xB3", 0U);
        break;
    default:
        break;
    }
}

void ui_app_update(uint32_t now_ms)
{
    KK_UI_Input in;
    KK_UI_EventId ev;
    KK_UI_ErrorInfo ei;
    static uint32_t last_text_ms;
    static bool ok_was_down;
    static bool ok_long_fired;
    static uint32_t ok_down_ms;
    bool ok_down;

    in.keys = buttons_raw_mask();
    in.encoder_delta = 0;

    (void)KK_UI_Update(now_ms, in);

    /* OK gestures, resolved here because KK_UI reports only key presses, not
     * holds:
     *   ECG page: short OK does nothing, LONG OK toggles sampling.
     *   HOME:     short OK opens the main menu on release, LONG OK toggles
     *             sampling (matching the bottom hint line).
     * Measuring the hold on the debounced button and acting on release keeps
     * the two gestures from colliding. */
    ok_down = buttons_is_down(BTN_OK);
    if (!ok_down) {
        if (ok_was_down && !ok_long_fired && s_current_page == PAGE_HOME
            && (uint32_t)(now_ms - ok_down_ms) < UI_OK_LONG_PRESS_MS) {
            /* Short OK on HOME: forward to the main menu. The navigation stack
             * is empty at the root, so the return-only CustomRequestClose()
             * cannot express this move. */
            (void)KK_UI_NavigateTo(PAGE_MAIN, now_ms);
            KK_UI_Invalidate();
        }
        ok_was_down = false;
        ok_long_fired = false;
    } else if (!ok_was_down) {
        ok_was_down = true;
        ok_long_fired = false;
        ok_down_ms = now_ms;
    } else if (!ok_long_fired
               && (s_current_page == PAGE_ECG || s_current_page == PAGE_HOME)
               && (uint32_t)(now_ms - ok_down_ms) >= UI_OK_LONG_PRESS_MS) {
        ok_long_fired = true;
        App_ToggleSampling();
        KK_UI_Invalidate();
    }

    /* A sampling run start or stop clears the trace, so a stopped ECG page
     * never keeps showing a frozen waveform that could be mistaken for live
     * signal, and a new run starts filling its window from a clean column 0. */
    {
        bool sampling_now = App_Sampling();
        if (sampling_now != s_sampling_was) {
            s_sampling_was = sampling_now;
            waveform_reset();
            KK_UI_Invalidate();
        }
    }

    while (KK_UI_PollEvent(&ev)) {
        apply_event(ev);
    }
    while (KK_UI_PollError(&ei)) {
        diagnostics_note_error((uint8_t)ei.code);
    }

    /* The switch shows the protocol's state, not what was last clicked here, so a
     * PC START_STREAM or the ECG page's KEY_OK is reflected rather than fought. */
    if (v_stream != protocol_service_streaming()) {
        v_stream = protocol_service_streaming();
        KK_UI_Invalidate();
    }

    if ((uint32_t)(now_ms - last_text_ms) >= 500U) {
        last_text_ms = now_ms;
        format_monitor_lines();
        format_status_lines();
        KK_UI_Invalidate();
    }
}
