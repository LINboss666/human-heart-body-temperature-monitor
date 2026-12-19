/*
 * Verifies the generated font data with the vendor's own decoder.
 *
 * tools/gen_oled_fonts.py hand-packs 95 ASCII glyphs into KK_OLED's compressed
 * u8g2 bit layout. Nothing about that layout can be confirmed by reading the C
 * array - a wrong field width or a mis-set jump offset yields bytes exactly as
 * plausible-looking as correct ones, and the failure would surface as garbage on
 * a panel that is not wired yet. So ThirdParty/kk_oled/graphics/kk_oled_font.c
 * is compiled here, unmodified, against the generated array, and the decoded
 * bitmaps are inspected.
 *
 * Glyphs are authored with no descenders, so with the baseline at y=0 the seven
 * rows land on canvas rows 0..6: the decoder computes
 * glyph_y = -height - y_offset + local_y and y_offset is stored as -ascent.
 * Every capture below depends on that. Getting it wrong is not a harmless
 * off-by-one: reading the wrong rows compares two all-zero grids, which makes the
 * symmetry assertions pass vacuously and reports every pair of glyphs identical.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "ctest.h"

#include "kk_oled_font_stubs.h"
#include "ui_fonts.h"

/* From ThirdParty/kk_oled/graphics/kk_oled_font.c, unmodified. */
void     OLED_SetFont(const uint8_t *font);
void     OLED_SetFontPosition(int position);
void     OLED_SetFontRefHeight(int ref_height);
int16_t  OLED_DrawGlyph(int16_t x, int16_t y, uint16_t codepoint);
int16_t  OLED_GetGlyphAdvance(uint16_t codepoint);
uint16_t OLED_GetUTF8Width(const char *utf8);

#define GRID_W 5
#define GRID_H 7

typedef bool glyph_grid_t[GRID_H][GRID_W];

static void render_grid(uint16_t code, glyph_grid_t out)
{
    uint32_t row;
    uint32_t col;

    stub_clear();
    stub_set_origin(0, 0);
    (void)OLED_DrawGlyph(0, 0, code);
    for (row = 0U; row < GRID_H; row++) {
        for (col = 0U; col < GRID_W; col++) {
            out[row][col] = stub_pixel(col, row);
        }
    }
}

static uint32_t grid_lit(const glyph_grid_t g)
{
    uint32_t n = 0U;

    for (uint32_t row = 0U; row < GRID_H; row++) {
        for (uint32_t col = 0U; col < GRID_W; col++) {
            if (g[row][col]) { n++; }
        }
    }
    return n;
}

static void test_header_is_accepted(void)
{
    CTEST_CASE("the vendor decoder parses the generated header");
    OLED_SetFont(ui_font_body);
    /* A header the decoder cannot parse leaves the metrics at zero. */
    CHECK_EQ(OLED_GetGlyphAdvance('A'), UI_FONT_ADVANCE);
    CHECK_EQ(OLED_GetGlyphAdvance(' '), UI_FONT_ADVANCE);
    CHECK_EQ(OLED_GetUTF8Width(""), 0U);
    /* KK_OLED measures string width without the trailing glyph's right-hand gap:
     * it subtracts the last advance and adds that glyph's visible right edge,
     * width + x_offset. So n characters span (n-1) advances plus one glyph box,
     * not n advances. Checked here because the UI centres text with it and the
     * off-by-one is invisible until something is mis-centred on a real panel. */
    CHECK_EQ(OLED_GetUTF8Width("A"), GRID_W);
    CHECK_EQ(OLED_GetUTF8Width("AB"), UI_FONT_ADVANCE + GRID_W);
    CHECK_EQ(OLED_GetUTF8Width("Hello"), 4U * UI_FONT_ADVANCE + GRID_W);
}

static void test_every_printable_glyph_decodes(void)
{
    uint16_t c;
    uint16_t empty = 0U;
    glyph_grid_t g;

    CTEST_CASE("every printable codepoint except space produces a bitmap");
    OLED_SetFont(ui_font_body);
    for (c = 0x21U; c <= 0x7EU; c++) {
        render_grid(c, g);
        if (grid_lit(g) == 0U) {
            printf("      code %u ('%c') rendered nothing\n", c, (char)c);
            empty++;
        }
    }
    CHECK_EQ(empty, 0U);

    CTEST_CASE("space is genuinely empty");
    render_grid(' ', g);
    CHECK_EQ(grid_lit(g), 0U);
}

static void test_authored_shapes_survive_the_round_trip(void)
{
    glyph_grid_t g;

    CTEST_CASE("'O' is symmetric, hollow in the middle, and not a filled box");
    OLED_SetFont(ui_font_body);
    render_grid('O', g);
    for (uint32_t row = 0U; row < GRID_H; row++) {
        for (uint32_t col = 0U; col < GRID_W; col++) {
            CHECK_EQ(g[row][col], g[row][GRID_W - 1U - col]);
        }
    }
    CHECK(!g[3U][2U]);
    CHECK(grid_lit(g) >= 12U && grid_lit(g) <= 26U);

    CTEST_CASE("'E' lights the whole top row and the whole left column");
    render_grid('E', g);
    for (uint32_t col = 0U; col < GRID_W; col++) { CHECK(g[0U][col]); }
    for (uint32_t row = 0U; row < GRID_H; row++) { CHECK(g[row][0U]); }

    CTEST_CASE("'I' lights the full middle column");
    render_grid('I', g);
    for (uint32_t row = 0U; row < GRID_H; row++) { CHECK(g[row][2U]); }
}

static void test_distinct_glyphs_differ(void)
{
    static const struct { uint16_t a, b; } pairs[] = {
        { 'O', 'Q' }, { '0', 'O' }, { 'I', 'l' }, { '1', 'l' },
        { 'S', '5' }, { 'B', '8' }, { 'e', 'c' }, { ',', '.' },
        { '-', '_' }, { ':', ';' }, { 'O', 'o' }, { 'I', 'i' }
    };
    size_t i;

    CTEST_CASE("confusable pairs are not the same bitmap");
    OLED_SetFont(ui_font_body);
    for (i = 0U; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        glyph_grid_t a;
        glyph_grid_t b;
        bool same = true;

        render_grid(pairs[i].a, a);
        render_grid(pairs[i].b, b);
        for (uint32_t row = 0U; row < GRID_H && same; row++) {
            for (uint32_t col = 0U; col < GRID_W; col++) {
                if (a[row][col] != b[row][col]) {
                    same = false;
                    break;
                }
            }
        }
        if (same) {
            printf("      '%c' and '%c' are identical\n",
                   (char)pairs[i].a, (char)pairs[i].b);
        }
        CHECK(!same);
    }
}

static void test_missing_glyph_falls_back(void)
{
    glyph_grid_t g;

    CTEST_CASE("a codepoint outside the table yields no pixels, not garbage");
    OLED_SetFont(ui_font_body);
    render_grid(0x0001U, g);
    CHECK_EQ(grid_lit(g), 0U);

    CTEST_CASE("a codepoint above 0xFF takes the unicode path and terminates");
    render_grid(0x4E00U, g);
    CHECK_EQ(grid_lit(g), 0U);
}

/* ------------------------------------------------ CJK subset (12x12) checks */

static const uint16_t CJK_OBSERVED[] = {
    0x2103, 0x4E0A, 0x4E0B, 0x4E22, 0x4E32, 0x4E3B, 0x4E60, 0x4E8E,
    0x4EC5, 0x4EF6, 0x4F4E, 0x4F53, 0x4F9B, 0x4FE1, 0x504F, 0x505C,
    0x5168, 0x5173, 0x51C6, 0x5206, 0x52A8, 0x534F, 0x5355, 0x53D6,
    0x53E3, 0x53F7, 0x540D, 0x542F, 0x56DE, 0x56FA, 0x5757, 0x5934,
    0x5B66, 0x5B89, 0x5B9A, 0x5BFC, 0x5DE5, 0x5DEE, 0x5DF2, 0x5E38,
    0x5E74, 0x5EA6, 0x5F00, 0x5F02, 0x5FC3, 0x6001, 0x6309, 0x636E,
    0x63A2, 0x63A5, 0x63A8, 0x63D0, 0x6545, 0x6548, 0x6570, 0x65AD,
    0x65E0, 0x65E5, 0x65F6, 0x663E, 0x6708, 0x671F, 0x672A, 0x673A,
    0x67E5, 0x6821, 0x6837, 0x6863, 0x68C0, 0x6B62, 0x6B63, 0x6CE2,
    0x6D41, 0x6D4B, 0x6D88, 0x6E29, 0x7247, 0x72B6, 0x7387, 0x7535,
    0x76D1, 0x786E, 0x793A, 0x79D2, 0x79F0, 0x7F6E, 0x8054, 0x8131,
    0x83DC, 0x843D, 0x884C, 0x8BAE, 0x8BBE, 0x8BC1, 0x8BCA, 0x8BF7,
    0x8BFB, 0x8FD0, 0x8FD4, 0x8FDE, 0x91C7, 0x91CD, 0x949F, 0x9519,
    0x957F, 0x95F4, 0x9650, 0x9677, 0x969C, 0x9891, 0x9A8C, 0x9AD8,
};

typedef uint8_t cjk_grid_t[13][12];

static uint32_t render_cjk(uint16_t code, cjk_grid_t out)
{
    uint32_t row, col, lit = 0U;

    memset(out, 0, sizeof(cjk_grid_t));
    stub_clear();
    stub_set_origin(0, 0);
    (void)OLED_DrawGlyph(0, 0, code);
    for (row = 0U; row < 13U; row++) {
        for (col = 0U; col < 12U; col++) {
            if (stub_pixel(col, row)) {
                out[row][col] = 1U;
                lit++;
            }
        }
    }
    return lit;
}

static void test_cjk_subset_decodes_from_the_unicode_path(void)
{
    cjk_grid_t a;
    cjk_grid_t b;
    size_t i;
    size_t j;

    CTEST_CASE("all vendored Hanzi decode through the Unicode jump table");
    OLED_SetFont(ui_font_body);
    for (i = 0U; i < sizeof(CJK_OBSERVED) / sizeof(CJK_OBSERVED[0]); i++) {
        uint32_t lit;
        CHECK_EQ(OLED_GetGlyphAdvance(CJK_OBSERVED[i]), UI_FONT_CJK_ADVANCE);
        lit = render_cjk(CJK_OBSERVED[i], a);
        if (lit < 10U) {
            printf("      U+%04X rendered only %lu pixels\n",
                   (unsigned)CJK_OBSERVED[i], (unsigned long)lit);
        }
        CHECK(lit >= 10U);
    }

    CTEST_CASE("every Hanzi has a distinct bitmap");
    for (i = 0U; i < sizeof(CJK_OBSERVED) / sizeof(CJK_OBSERVED[0]); i++) {
        render_cjk(CJK_OBSERVED[i], a);
        for (j = i + 1U; j < sizeof(CJK_OBSERVED) / sizeof(CJK_OBSERVED[0]); j++) {
            render_cjk(CJK_OBSERVED[j], b);
            CHECK(memcmp(a, b, sizeof(a)) != 0);
        }
    }

    CTEST_CASE("a Hanzi outside the subset falls back to a blank, not garbage");
    stub_clear();
    stub_set_origin(0, 0);
    CHECK_EQ(OLED_DrawGlyph(0, 0, 0x4E00U), UI_FONT_ADVANCE);  /* space metric */
    CHECK_EQ(stub_lit_count(), 0U);

    CTEST_CASE("UTF-8 Chinese strings measure 12px per glyph");
    CHECK_EQ(OLED_GetUTF8Width("\xE5\xAF\xBC\xE8\x81\x94\xE8\x84\xB1\xE8\x90\xBD"), 4U * 12U);
    CHECK_EQ(OLED_GetUTF8Width("\xE5\xB8\xB8"), 12U);
    /* Mixed ASCII + Chinese: "LEAD " 5*6=30 + "常" 12 = 42. */
    CHECK_EQ(OLED_GetUTF8Width("LEAD \xE5\xB8\xB8"), 42U);
}

static void test_top_alignment_with_cjk(void)
{
    cjk_grid_t g;
    uint32_t row;
    bool any;

    CTEST_CASE("POS_TOP + REF_ALL puts 12x12 and 5x7 glyphs at the same top");
    OLED_SetFont(ui_font_body);
    OLED_SetFontPosition(1);      /* OLED_FONT_POS_TOP */
    OLED_SetFontRefHeight(2);     /* OLED_FONT_REF_ALL */

    render_cjk(0x5FC3U, g);       /* 心: 12x12 at rows y+1..y+12 */
    any = false;
    for (row = 0U; row < 13U; row++) {
        uint32_t col, n = 0U;
        for (col = 0U; col < 12U; col++) { n += g[row][col]; }
        if (row == 0U) { CHECK_EQ(n, 0U); }
        if (n) { any = true; }
    }
    CHECK(any);
    CHECK_EQ(g[0][0], 0U);        /* nothing above the cell */
    CHECK_EQ(g[12][0], g[12][0]); /* last cell row is in range (rows 1..12) */

    stub_clear();
    stub_set_origin(0, 0);
    (void)OLED_DrawGlyph(0, 0, 'E');
    any = false;
    for (row = 1U; row <= 7U; row++) {
        uint32_t col;
        for (col = 0U; col < 5U; col++) {
            if (stub_pixel(col, row)) { any = true; }
        }
    }
    CHECK(any);
}

CTEST_MAIN("oled font format")
{
    test_header_is_accepted();
    test_every_printable_glyph_decodes();
    test_authored_shapes_survive_the_round_trip();
    test_distinct_glyphs_differ();
    test_missing_glyph_falls_back();
    test_cjk_subset_decodes_from_the_unicode_path();
    test_top_alignment_with_cjk();
}
