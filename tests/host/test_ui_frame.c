/*
 * Does the shipping interface actually draw, and does what it drew reach the bus?
 *
 * This is the regression test for the defect that made a real OLED stay black
 * while every layer reported success: ui_app_init() used to hand KK_UI_Init() the
 * address of a stack-local KK_UI_App, and KK_UI stores that pointer and reads the
 * page tables through it on every later frame. The test compiles the shipping
 * ui_app.c, KK_UI and the KK_OLED graphics core unchanged, and replaces only the
 * I2C driver - with a shadow panel that records the exact page and column writes
 * the real driver would have performed - plus the handful of service calls
 * ui_app.c needs. Nothing is faked at the interface level: the tables under test
 * are the ones that ship.
 *
 * The thresholds are deliberately loose. The point is not the pixel count of the
 * main menu, it is that a frame is produced, submitted and different from blank -
 * all three of which were false with the dangling descriptor.
 */
#include <stdio.h>
#include <string.h>

#include "ctest.h"

#include "diagnostics/diagnostics.h"
#include "kk_oled.h"
#include "kk_ui.h"
#include "kk_ui_internal.h"
#include "ui/ui_app.h"

#define UI_HOST_PAGES   8U
#define UI_HOST_COLS    128U
#define UI_HOST_CELLS   (UI_HOST_PAGES * UI_HOST_COLS)

/* A menu with a header row and six rows cannot be under ~400 lit pixels; a blank
 * frame is exactly zero. The dashboard (time + HR + body temp + OK hint) is
 * sparser but still well above a single text row. Anything between proves the
 * same thing: a frame is produced, submitted and different from blank. */
#define UI_MIN_LIT_PIXELS  100U
/* Enough frames that the old bug had to walk over reused stack a dozen times. */
#define UI_FRAME_COUNT     60U

extern uint8_t ui_host_shadow[UI_HOST_PAGES][UI_HOST_COLS];
extern uint32_t ui_host_bytes_written;
extern uint32_t ui_host_transactions;

static uint32_t lit_pixels(void)
{
    uint32_t n = 0U;
    uint32_t i;
    uint8_t bit;

    for (i = 0U; i < UI_HOST_CELLS; i++) {
        for (bit = 0U; bit < 8U; bit++) {
            if (((&ui_host_shadow[0][0])[i] >> bit) & 1U) {
                n++;
            }
        }
    }
    return n;
}

static uint8_t pages_with_content(void)
{
    uint8_t page;
    uint8_t n = 0U;

    for (page = 0U; page < UI_HOST_PAGES; page++) {
        uint8_t x;
        bool any = false;

        for (x = 0U; x < UI_HOST_COLS && !any; x++) {
            any = ui_host_shadow[page][x] != 0U;
        }
        if (any) {
            n++;
        }
    }
    return n;
}

static void test_interface_draws_a_frame(void)
{
    uint32_t bytes_before;
    uint32_t transactions_before;
    uint32_t lit_after_init;
    const KK_UI_PageRoute *route;
    unsigned frame;

    CTEST_CASE("ui_app_init() accepts the shipping tables");
    memset(ui_host_shadow, 0, sizeof(ui_host_shadow));
    ui_host_bytes_written = 0U;
    ui_host_transactions = 0U;
    diagnostics_init();
    ui_app_init();

    CHECK(kk_ui.initialized == 1U);
    CHECK(diagnostics()->oled_present);
    CHECK_EQ(diagnostics()->last_error_code, 0U);
    CHECK(kk_ui.display_fault == 0U);
    CHECK(kk_ui.error_valid == 0U);

    CTEST_CASE("the description is still readable after ui_app_init() returned");
    /* Every draw reads through this pointer, so this is the lifetime question in
     * one line: it is fine while the struct is in scope and garbage after. */
    route = KK_UI_GetRoute(kk_ui.current.page);
    CHECK(route != NULL);
    if (route != NULL) {
        /* The root is the CUSTOM dashboard now, not a menu. */
        CHECK_EQ(route->type, (int)KK_UI_PAGE_CUSTOM);
        CHECK(kk_ui.app->menu_pages != NULL);
        CHECK(kk_ui.app->menu_pages[0].title != NULL);
        printf("    root page %u is a CUSTOM dashboard; menu[0] titled \"%s\"\n",
               (unsigned)kk_ui.current.page,
               kk_ui.app->menu_pages[0].title);
    }

    CTEST_CASE("one real scene and one real update put pixels on the bus");
    transactions_before = ui_host_transactions;
    KK_UI_DrawScene(1000U);
    (void)OLED_Update();
    lit_after_init = lit_pixels();

    printf("    dashboard: %lu lit pixels over %u of %u page rows, "
           "%lu bytes sent in %lu writes\n",
           (unsigned long)lit_after_init, (unsigned)pages_with_content(),
           UI_HOST_PAGES, (unsigned long)ui_host_bytes_written,
           (unsigned long)(ui_host_transactions - transactions_before));
    CHECK(ui_host_bytes_written > 0U);
    CHECK(lit_after_init > UI_MIN_LIT_PIXELS);
    /* Time, HR, body temp and the OK hint span more than one page row. */
    CHECK(pages_with_content() >= 2U);

    CTEST_CASE("the frame is submitted, not left pending forever");
    /* After a successful blocking update the stable frame is what was drawn, and
     * the draw buffer has been cleared for the next one. */
    CHECK(kk_ui.frame_ready == 0U);
    CHECK(kk_ui.transfer_active == 0U);

    CTEST_CASE("dozens of real frames neither crash nor corrupt the descriptor");
    bytes_before = ui_host_bytes_written;
    transactions_before = ui_host_transactions;
    for (frame = 0U; frame < UI_FRAME_COUNT; frame++) {
        ui_app_update(1000U + (frame * 20U));
    }

    printf("    %u frames: %lu lit pixels still standing, %lu more bytes sent, "
           "page %u row %u\n",
           frame, (unsigned long)lit_pixels(),
           (unsigned long)(ui_host_bytes_written - bytes_before),
           (unsigned)kk_ui.current.page, (unsigned)kk_ui.current.selected);
    CHECK(lit_pixels() > UI_MIN_LIT_PIXELS);
    CHECK(kk_ui.initialized == 1U);
    CHECK(kk_ui.display_fault == 0U);
    CHECK(kk_ui.error_valid == 0U);
    CHECK_EQ(kk_ui.current.page, 1U);
    /* The descriptor still says what it said at init: same menu, same title. */
    CHECK(kk_ui.app->menu_pages[0].title != NULL);
    CHECK(strcmp(kk_ui.app->menu_pages[0].title, "主菜单") == 0);
    CHECK_EQ(kk_ui.app->route_count, 8U);
    /* Nothing new needed to be drawn every frame; a stable menu is a stable
     * frame. What must not happen is the interface going blank again. */
    CHECK(lit_pixels() == lit_after_init || lit_pixels() > UI_MIN_LIT_PIXELS);
    CHECK(ui_host_transactions >= transactions_before);
}

extern bool ui_host_ok_down;
extern uint32_t ui_host_sampling_toggles;
extern bool ui_host_sampling;

static uint32_t lit_pixels_in(int y0, int y1, int x0, int x1)
{
    uint32_t n = 0U;
    int y, x;
    for (y = y0; y <= y1; y++) {
        for (x = x0; x <= x1; x++) {
            uint8_t b = ui_host_shadow[y / 8][x];
            if (b & (uint8_t)(1U << (y % 8))) {
                n++;
            }
        }
    }
    return n;
}

static void test_ecg_page_hr_box_and_long_press_sampling(void)
{
    uint32_t t;

    CTEST_CASE("ECG page reserves the top-right box for heart rate");
    memset(ui_host_shadow, 0, sizeof(ui_host_shadow));
    diagnostics_init();
    ui_host_ok_down = false;
    ui_host_sampling = false;
    ui_host_sampling_toggles = 0U;
    ui_app_init();

    /* Page ids in ui_app.c's route table: 1 HOME, 2 MAIN MENU, 3 ECG. KK_UI
     * forbids CUSTOM -> CUSTOM directly, so go through the menu like a user:
     * HOME OK -> MAIN MENU, then the menu item opens the ECG page. */
    CHECK_EQ(KK_UI_NavigateTo(2U, 100U), KK_UI_OK);
    for (t = 120U; t <= 520U; t += 20U) {
        ui_app_update(t);
    }
    CHECK_EQ(KK_UI_NavigateTo(3U, 600U), KK_UI_OK);
    for (t = 620U; t <= 1020U; t += 20U) {
        ui_app_update(t);
    }
    /* The framing box spans x 84..127, y 0..15 and must be visible even with no
     * HR yet ("HR" + "--" + border). Top-left "ECG" occupies x<40, so lit pixels
     * in the top-right band prove the dedicated area exists. */
    CHECK(lit_pixels_in(0, 15, 84, 127) > 20U);
    CHECK(lit_pixels_in(0, 15, 0, 40) > 5U);
    /* The idle hint replaces the recording text on the bottom row. */

    CTEST_CASE("a short OK press on the ECG page does not toggle sampling");
    ui_host_ok_down = true;
    ui_app_update(1100U);
    ui_app_update(1200U);
    ui_host_ok_down = false;
    ui_app_update(1220U);
    CHECK_EQ(ui_host_sampling_toggles, 0U);
    CHECK(!ui_host_sampling);

    CTEST_CASE("holding OK >= UI_OK_LONG_PRESS_MS toggles sampling once");
    ui_host_ok_down = true;
    ui_app_update(1500U);                       /* press edge */
    ui_app_update(1500U + UI_OK_LONG_PRESS_MS - 1U);
    CHECK_EQ(ui_host_sampling_toggles, 0U);
    ui_app_update(1500U + UI_OK_LONG_PRESS_MS);  /* threshold reached */
    CHECK_EQ(ui_host_sampling_toggles, 1U);
    CHECK(ui_host_sampling);
    ui_app_update(1500U + UI_OK_LONG_PRESS_MS + 500U);
    CHECK_EQ(ui_host_sampling_toggles, 1U);     /* no repeat while held */
    ui_host_ok_down = false;
    ui_app_update(1500U + UI_OK_LONG_PRESS_MS + 600U);

    CTEST_CASE("a second long press stops sampling again");
    ui_host_ok_down = true;
    ui_app_update(3000U);
    ui_app_update(3000U + UI_OK_LONG_PRESS_MS);
    CHECK_EQ(ui_host_sampling_toggles, 2U);
    CHECK(!ui_host_sampling);
    ui_host_ok_down = false;
    ui_app_update(4000U);
}

static void pump_ui(uint32_t from, uint32_t to)
{
    uint32_t t;
    for (t = from; t <= to; t += 20U) {
        ui_app_update(t);
    }
}

static void push_demo(uint32_t first, uint32_t n)
{
    uint32_t i;
    for (i = 0U; i < n; i++) {
        ui_app_push_waveform((i & 1U) ? (int16_t)12 : (int16_t)-12, first + i);
    }
}

static void send_time_base_key(KK_UI_InputAction action)
{
    KK_UI_InputEvent ev;
    ev.action = action;
    ev.source = KK_UI_INPUT_PRESS;
    ev.steps = 1U;
    /* Page id 3 is PAGE_ECG in ui_app.c's route table. */
    KK_UI_CustomOnInput(3U, ev);
}

static void redraw(uint32_t at)
{
    KK_UI_Invalidate();
    pump_ui(at, at + 80U);
}

static void test_ecg_ten_second_window_and_time_base_zoom(void)
{
    CTEST_CASE("ECG page defaults to the 10 s trace window (78 samples/column)");
    diagnostics_init();
    ui_host_ok_down = false;
    ui_host_sampling = false;
    ui_host_sampling_toggles = 0U;
    ui_app_init();
    CHECK_EQ(KK_UI_NavigateTo(2U, 100U), KK_UI_OK);
    pump_ui(120U, 520U);
    CHECK_EQ(KK_UI_NavigateTo(3U, 600U), KK_UI_OK);
    pump_ui(620U, 1020U);
    /* Trace band rows 14..49 are empty until a column has completed. */
    CHECK_EQ(lit_pixels_in(14, 49, 0, 127), 0U);

    CTEST_CASE("77 samples do not yet fill one 10 s column; the 78th does");
    push_demo(0U, 77U);
    redraw(1040U);
    CHECK_EQ(lit_pixels_in(14, 49, 0, 127), 0U);
    push_demo(77U, 1U);
    redraw(1140U);
    CHECK(lit_pixels_in(14, 49, 0, 0) > 0U);
    CHECK_EQ(lit_pixels_in(14, 49, 1, 127), 0U);

    CTEST_CASE("the next 78 samples light column 1 (the trace is 10 s wide)");
    push_demo(78U, 78U);
    redraw(1240U);
    CHECK(lit_pixels_in(14, 49, 1, 1) > 0U);

    CTEST_CASE("UP zooms to the 5 s base: columns complete every 39 samples");
    send_time_base_key(KK_UI_INPUT_UP);
    redraw(1340U);
    CHECK_EQ(lit_pixels_in(14, 49, 0, 127), 0U);   /* time-base change clears */
    push_demo(200U, 38U);
    redraw(1440U);
    CHECK_EQ(lit_pixels_in(14, 49, 0, 127), 0U);
    push_demo(238U, 1U);
    redraw(1540U);
    CHECK(lit_pixels_in(14, 49, 0, 0) > 0U);

    CTEST_CASE("DOWN returns to 10 s and clamps there (no wrap past the default)");
    send_time_base_key(KK_UI_INPUT_DOWN);
    send_time_base_key(KK_UI_INPUT_DOWN);
    redraw(1640U);
    CHECK_EQ(lit_pixels_in(14, 49, 0, 127), 0U);
    push_demo(300U, 77U);
    redraw(1740U);
    CHECK_EQ(lit_pixels_in(14, 49, 0, 127), 0U);
    push_demo(377U, 1U);
    redraw(1840U);
    CHECK(lit_pixels_in(14, 49, 0, 0) > 0U);

    CTEST_CASE("three UP presses reach the 1 s base: 8 samples per column");
    send_time_base_key(KK_UI_INPUT_UP);
    send_time_base_key(KK_UI_INPUT_UP);
    send_time_base_key(KK_UI_INPUT_UP);
    redraw(1940U);
    CHECK_EQ(lit_pixels_in(14, 49, 0, 127), 0U);
    push_demo(400U, 7U);
    redraw(2040U);
    CHECK_EQ(lit_pixels_in(14, 49, 0, 127), 0U);
    push_demo(407U, 1U);
    redraw(2140U);
    CHECK(lit_pixels_in(14, 49, 0, 0) > 0U);

    CTEST_CASE("UP clamps at the 1 s base instead of wrapping");
    send_time_base_key(KK_UI_INPUT_UP);
    redraw(2240U);
    /* No time-base change, so the trace was not cleared: column 0 is still the
     * 1 s column from the previous case, and column 1 is still empty. */
    CHECK(lit_pixels_in(14, 49, 0, 0) > 0U);
    CHECK_EQ(lit_pixels_in(14, 49, 1, 127), 0U);
    push_demo(500U, 7U);
    redraw(2340U);
    CHECK_EQ(lit_pixels_in(14, 49, 1, 127), 0U);
    push_demo(507U, 1U);
    redraw(2440U);
    CHECK(lit_pixels_in(14, 49, 1, 1) > 0U);
}

static void test_home_ok_short_menu_and_long_sampling(void)
{
    CTEST_CASE("HOME short OK opens the main menu on release, not on press");
    diagnostics_init();
    ui_host_ok_down = false;
    ui_host_sampling = false;
    ui_host_sampling_toggles = 0U;
    ui_app_init();
    CHECK_EQ(kk_ui.current.page, 1U);

    ui_host_ok_down = true;
    ui_app_update(100U);
    ui_app_update(200U);
    CHECK_EQ(kk_ui.current.page, 1U);          /* still HOME while held */
    ui_host_ok_down = false;
    ui_app_update(220U);
    CHECK_EQ(kk_ui.current.page, 2U);          /* release -> main menu */
    CHECK_EQ(ui_host_sampling_toggles, 0U);

    CTEST_CASE("HOME long OK starts sampling and stays on the dashboard");
    pump_ui(240U, 560U);
    CHECK_EQ(KK_UI_NavigateBack(600U), KK_UI_OK);
    pump_ui(620U, 1020U);
    CHECK_EQ(kk_ui.current.page, 1U);
    ui_host_ok_down = true;
    ui_app_update(1100U);
    ui_app_update(1100U + UI_OK_LONG_PRESS_MS - 1U);
    CHECK_EQ(ui_host_sampling_toggles, 0U);
    ui_app_update(1100U + UI_OK_LONG_PRESS_MS);
    CHECK_EQ(ui_host_sampling_toggles, 1U);
    CHECK(ui_host_sampling);
    CHECK_EQ(kk_ui.current.page, 1U);
    ui_host_ok_down = false;
    ui_app_update(1100U + UI_OK_LONG_PRESS_MS + 100U);
    CHECK_EQ(kk_ui.current.page, 1U);          /* long release: no menu */
    CHECK_EQ(ui_host_sampling_toggles, 1U);

    CTEST_CASE("a second HOME long OK stops sampling");
    ui_host_ok_down = true;
    ui_app_update(2500U);
    ui_app_update(2500U + UI_OK_LONG_PRESS_MS);
    CHECK_EQ(ui_host_sampling_toggles, 2U);
    CHECK(!ui_host_sampling);
    ui_host_ok_down = false;
    ui_app_update(4000U);
}

CTEST_MAIN("ui frame (real interface, host shadow panel)")
{
    test_interface_draws_a_frame();
    test_ecg_page_hr_box_and_long_press_sampling();
    test_ecg_ten_second_window_and_time_base_zoom();
    test_home_ok_short_menu_and_long_sampling();
}
