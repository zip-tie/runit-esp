/**
 * @file sys_render_test_screen.c
 * @brief Built-in LVGL 9.3 diagnostic test screen for sys_render (OP_TEST_SCREEN).
 *        Draws a full-frame border, origin marker (0,0), RGB colour swatches, animated bar and
 *        a live counter of the seconds since it was drawn, so SPI wiring, BGR/invert flags, rotation
 *        and DMA flushes can be verified at a glance.
 */
#include <stdint.h>

#include "lvgl.h"
#include "sys_render_test_screen.h"

/** @brief The test screen's timer; it lives as long as the bar */
static lv_timer_t *s_test_timer;
/** @brief The animated bar of the test screen */
static lv_obj_t *s_test_bar;
/** @brief The live counter label of the test screen */
static lv_obj_t *s_test_tick_lbl;
/** @brief Timer ticks since the screen was drawn (100 ms each) */
static uint32_t s_test_ticks;

/**
 * @brief The timer callback: counts a tick, moves the bar and updates the counter label.
 * @param[in] t The timer (unused)
 */
static void test_timer_cb(lv_timer_t *t)
{
    (void)t;
    s_test_ticks++;
    lv_bar_set_value(s_test_bar, (int32_t)((s_test_ticks * 4u) % 101u), LV_ANIM_OFF);
    lv_label_set_text_fmt(s_test_tick_lbl, "LIVE  t=%lu.%lus", (unsigned long)(s_test_ticks / 10u),
                          (unsigned long)(s_test_ticks % 10u));
}

/**
 * @brief LV_EVENT_DELETE of the bar, which goes with the screen it is on (a clean or a delete of the screen, or of
 * the display): ends the timer before it can touch the deleted objects.
 * @param[in] e The event (unused)
 */
static void on_bar_deleted(lv_event_t *e)
{
    (void)e;
    lv_timer_delete(s_test_timer);
}

/**
 * @brief Makes one colour swatch: a 62 x 54 box filled with `rgb`, labelled with `text`.
 * @param[in] parent The object the swatch is created in
 * @param[in] rgb The fill colour, 0xRRGGBB
 * @param[in] text The label shown in the box
 * @return The box
 */
static lv_obj_t *make_swatch(lv_obj_t *parent, uint32_t rgb, const char *text)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_set_size(box, 62, 54);
    lv_obj_set_style_bg_color(box, lv_color_hex(rgb), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(box, 1, 0);
    lv_obj_set_style_border_color(box, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_radius(box, 6, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lbl = lv_label_create(box);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(lbl);
    return box;
}

void sys_render_lvgl_draw_test_screen(void)
{
    lv_obj_t *scr = lv_screen_active();
    if (scr == NULL) {
        return;
    }
    lv_obj_clean(scr); /* a test screen drawn before ends here, with its timer */
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0F172A), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(scr, 2, 0);
    lv_obj_set_style_border_color(scr, lv_color_hex(0x38BDF8), 0);
    lv_obj_set_style_pad_all(scr, 0, 0);

    lv_obj_t *tl = lv_label_create(scr);
    lv_label_set_text(tl, "0,0");
    lv_obj_set_style_text_font(tl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(tl, lv_color_hex(0x64748B), 0);
    lv_obj_align(tl, LV_ALIGN_TOP_LEFT, 6, 4);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "runIT ESP32");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x38BDF8), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 16);

    lv_obj_t *sub = lv_label_create(scr);
    lv_label_set_text(sub, "SPI LCD + LVGL OK");
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(0xE2E8F0), 0);
    lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 46);

    lv_obj_t *row = lv_obj_create(scr);
    lv_obj_set_size(row, 212, 64);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 4, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(row, LV_ALIGN_CENTER, 0, -4);

    (void)make_swatch(row, 0xFF0000, "R");
    (void)make_swatch(row, 0x00C800, "G");
    (void)make_swatch(row, 0x0000FF, "B");

    s_test_bar = lv_bar_create(scr);
    lv_obj_set_size(s_test_bar, 196, 16);
    lv_bar_set_range(s_test_bar, 0, 100);
    lv_bar_set_value(s_test_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_test_bar, lv_color_hex(0x1E293B), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_test_bar, lv_color_hex(0x22C55E), LV_PART_INDICATOR);
    lv_obj_align(s_test_bar, LV_ALIGN_BOTTOM_MID, 0, -56);

    s_test_tick_lbl = lv_label_create(scr);
    lv_label_set_text(s_test_tick_lbl, "LIVE  t=0.0s");
    lv_obj_set_style_text_font(s_test_tick_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_test_tick_lbl, lv_color_hex(0xFACC15), 0);
    lv_obj_align(s_test_tick_lbl, LV_ALIGN_BOTTOM_MID, 0, -24);

    s_test_ticks = 0;
    s_test_timer = lv_timer_create(test_timer_cb, 100, NULL);
    lv_obj_add_event_cb(s_test_bar, on_bar_deleted, LV_EVENT_DELETE, NULL);
}
