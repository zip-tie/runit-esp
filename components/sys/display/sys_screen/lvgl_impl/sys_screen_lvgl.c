/**
 * @file sys_screen_lvgl.c
 * @brief The objects' engine on LVGL 9.3: sys_screen_driver. A widget type is a row of k_widgets (how it is
 *        made, the properties of its own); the properties every object shares are set here once. Every object
 *        gets a callback on LV_EVENT_DELETE with its ID as the event's user data, which frees its slot. Called
 *        only under the render lock. Not tested on the host.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "lvgl.h"

#include "sys_render.h"
#include "sys_screen.h"
#include "sys_screen_chart.h"
#include "sys_screen_interface.h"

/**
 * @brief A widget type on LVGL: how it is made and how it sets the properties of its own.
 */
typedef struct {
    /** @brief Makes the widget in `parent`; NULL when none was made */
    lv_obj_t *(*create)(lv_obj_t *parent);
    /**
     * @brief Sets property `prop` of the type's own (checked already); NULL: the type has none.
     * @return false when `prop` is not one of its own: the shared ones then set it
     */
    bool (*set)(lv_obj_t *obj, sys_screen_prop_e prop, const uint8_t *data, uint32_t len);
} widget_t;

/** @brief The display's own blank screen, remembered before the first show: deleting the active screen loads it */
static lv_obj_t *s_blank;

_Static_assert(SYS_SCREEN_RADIUS_ROUND == LV_RADIUS_CIRCLE, "the round radius is LVGL's");

/** @brief The fonts by sys_screen_font_e: each one LV_FONT_MONTSERRAT_<n> of lv_conf.h */
static const lv_font_t *const k_fonts[SYS_SCREEN_FONT_LAST + 1] = {
    [SYS_SCREEN_FONT_12] = &lv_font_montserrat_12,
    [SYS_SCREEN_FONT_14] = &lv_font_montserrat_14,
    [SYS_SCREEN_FONT_16] = &lv_font_montserrat_16,
    [SYS_SCREEN_FONT_24] = &lv_font_montserrat_24,
};

/* ---- values ---------------------------------------------------------------------------------------------------- */

/**
 * @brief A little-endian i16 of a value (X, Y, WIDTH, HEIGHT, POINTS, RADIUS, BORDER_WIDTH).
 * @param[in] data At least 2 bytes
 * @return The value
 */
static int16_t le16(const uint8_t *data)
{
    int16_t v;
    memcpy(&v, data, sizeof(v));
    return v;
}

/**
 * @brief A little-endian i32 of a value (VALUE, a colour, a half of RANGE).
 * @param[in] data At least 4 bytes
 * @return The value
 */
static int32_t le32(const uint8_t *data)
{
    int32_t v;
    memcpy(&v, data, sizeof(v));
    return v;
}

/**
 * @brief A colour of a value, or the theme's primary for an empty one (what a widget's own colour resets to).
 * @param obj The object, for its theme
 * @param data The colour, u32 0xRRGGBB little-endian
 * @param len 4, or 0 for the theme's
 * @return The colour
 */
static lv_color_t color_or_primary(lv_obj_t *obj, const uint8_t *data, uint32_t len)
{
    return len == 0u ? lv_theme_get_color_primary(obj) : lv_color_hex((uint32_t)le32(data));
}

/* ---- local styles ---------------------------------------------------------------------------------------------- */

/** @brief What a style property's value is made of */
typedef enum sys_screen_kind_e : uint8_t {
    KIND_NUM,    /**< an i16 (a coordinate, a size, an opacity) */
    KIND_COLOR,  /**< a u32 0xRRGGBB */
    KIND_FONT,   /**< a sys_screen_font_e of one byte */
} sys_screen_kind_e;

/**
 * @brief Sets local style `prop` of `obj` at `sel`, only when it differs (LVGL refreshes the object on every
 * set); 0 bytes remove it, restoring the theme's or the inherited value.
 * @param obj The LVGL object
 * @param prop LV_STYLE_*
 * @param sel Style selector (part)
 * @param kind sys_screen_kind_e of the value
 * @param data The value, little-endian
 * @param len Its bytes, 0 to remove
 */
static void style_set(lv_obj_t *obj, lv_style_prop_t prop, lv_style_selector_t sel, sys_screen_kind_e kind,
                      const uint8_t *data, uint32_t len)
{
    lv_style_value_t cur;
    const bool found = lv_obj_get_local_style_prop(obj, prop, &cur, sel) == LV_STYLE_RES_FOUND;
    if (len == 0u) {
        if (found) {
            lv_obj_remove_local_style_prop(obj, prop, sel);
        }
        return;
    }
    lv_style_value_t v;
    bool same;
    switch (kind) {
    case KIND_COLOR:
        v.color = lv_color_hex((uint32_t)le32(data));
        same = found && lv_color_eq(cur.color, v.color);
        break;
    case KIND_FONT:
        v.ptr = k_fonts[data[0]];
        same = found && cur.ptr == v.ptr;
        break;
    default:
        v.num = le16(data);
        same = found && cur.num == v.num;
        break;
    }
    if (!same) {
        lv_obj_set_local_style_prop(obj, prop, v, sel);
    }
}

/* ---- the properties every object shares ------------------------------------------------------------------------ */

/** @brief A property every object shares: the local style of its main part that holds it */
typedef struct {
    lv_style_prop_t style;
    sys_screen_kind_e kind;
} shared_t;

/** @brief The shared properties by sys_screen_prop_e */
static const shared_t k_shared[SYS_SCREEN_PROP_LAST + 1] = {
    [SYS_SCREEN_PROP_X]            = {LV_STYLE_X, KIND_NUM},
    [SYS_SCREEN_PROP_Y]            = {LV_STYLE_Y, KIND_NUM},
    [SYS_SCREEN_PROP_WIDTH]        = {LV_STYLE_WIDTH, KIND_NUM},
    [SYS_SCREEN_PROP_HEIGHT]       = {LV_STYLE_HEIGHT, KIND_NUM},
    [SYS_SCREEN_PROP_TEXT_COLOR]   = {LV_STYLE_TEXT_COLOR, KIND_COLOR},
    [SYS_SCREEN_PROP_BG_COLOR]     = {LV_STYLE_BG_COLOR, KIND_COLOR},
    [SYS_SCREEN_PROP_BORDER_COLOR] = {LV_STYLE_BORDER_COLOR, KIND_COLOR},
    [SYS_SCREEN_PROP_FONT]         = {LV_STYLE_TEXT_FONT, KIND_FONT},
    [SYS_SCREEN_PROP_RADIUS]       = {LV_STYLE_RADIUS, KIND_NUM},
    [SYS_SCREEN_PROP_BORDER_WIDTH] = {LV_STYLE_BORDER_WIDTH, KIND_NUM},
};

/**
 * @brief A property every object takes the same way: whether it is shown is a flag, the others are styles by k_shared; a
 * background colour also makes the background opaque, and its reset removes that opacity again.
 * @param obj The screen or the widget
 * @param prop sys_screen_prop_e, VISIBLE or one of k_shared
 * @param data The value, little-endian
 * @param len Its bytes (0 resets)
 */
static void shared_set(lv_obj_t *obj, sys_screen_prop_e prop, const uint8_t *data, uint32_t len)
{
    if (prop == SYS_SCREEN_PROP_VISIBLE) {
        lv_obj_set_flag(obj, LV_OBJ_FLAG_HIDDEN, data[0] == 0u);
        return;
    }
    style_set(obj, k_shared[prop].style, LV_PART_MAIN, k_shared[prop].kind, data, len);
    if (prop == SYS_SCREEN_PROP_BG_COLOR) {
        static const uint8_t cover[2] = {LV_OPA_COVER, 0u};
        style_set(obj, LV_STYLE_BG_OPA, LV_PART_MAIN, KIND_NUM, cover, len == 0u ? 0u : sizeof(cover));
    }
}

/* ---- the widget types ------------------------------------------------------------------------------------------ */

/**
 * @brief A plain LVGL object, non-scrollable: a screen (no parent) or a container.
 * @param parent The parent's object, NULL for a screen
 * @return The object, NULL when none was made
 */
static lv_obj_t *plain_create(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_obj_create(parent);
    if (obj != NULL) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    }
    return obj;
}

/**
 * @brief A label's own: TEXT, skipped when unchanged; LVGL copies it, with its NUL.
 * @param obj The label
 * @param prop sys_screen_prop_e
 * @param data The text's bytes
 * @param len Their count
 * @return true when the property is the label's own, else false
 */
static bool label_set(lv_obj_t *obj, sys_screen_prop_e prop, const uint8_t *data, uint32_t len)
{
    if (prop != SYS_SCREEN_PROP_TEXT) {
        return false;
    }
    const char *cur = lv_label_get_text(obj);
    if (cur != NULL && strlen(cur) == len && (len == 0u || memcmp(cur, data, len) == 0)) {
        return true;
    }
    if (len == 0u) {
        lv_label_set_text(obj, "");  // a precision of 0 would read `data` up to a NUL it does not have
    } else {
        lv_label_set_text_fmt(obj, "%.*s", (int)len, (const char *)data);
    }
    return true;
}

/**
 * @brief A bar's own: VALUE without animation, RANGE, INDICATOR_COLOR (the filled part).
 * @param obj The bar
 * @param prop sys_screen_prop_e
 * @param data The value, little-endian
 * @param len Its bytes
 * @return true when the property is the bar's own, else false
 */
static bool bar_set(lv_obj_t *obj, sys_screen_prop_e prop, const uint8_t *data, uint32_t len)
{
    switch (prop) {
    case SYS_SCREEN_PROP_VALUE:
        lv_bar_set_value(obj, le32(data), LV_ANIM_OFF);
        return true;
    case SYS_SCREEN_PROP_RANGE:
        lv_bar_set_range(obj, le32(data), le32(data + 4));
        return true;
    case SYS_SCREEN_PROP_INDICATOR_COLOR:
        style_set(obj, LV_STYLE_BG_COLOR, LV_PART_INDICATOR, KIND_COLOR, data, len);
        return true;
    default:
        return false;
    }
}

/**
 * @brief An arc that only shows its value: no knob and not clickable.
 * @param parent The parent's object
 * @return The arc, NULL when none was made
 */
static lv_obj_t *arc_create(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_arc_create(parent);
    if (obj != NULL) {
        lv_obj_remove_style(obj, NULL, LV_PART_KNOB);
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    }
    return obj;
}

/**
 * @brief An arc's own: VALUE, RANGE, INDICATOR_COLOR (the filled arc), BG_COLOR (the track's arc, not a box).
 * @param obj The arc
 * @param prop sys_screen_prop_e
 * @param data The value, little-endian
 * @param len Its bytes
 * @return true when the property is the arc's own, else false
 */
static bool arc_set(lv_obj_t *obj, sys_screen_prop_e prop, const uint8_t *data, uint32_t len)
{
    switch (prop) {
    case SYS_SCREEN_PROP_VALUE:
        lv_arc_set_value(obj, le32(data));
        return true;
    case SYS_SCREEN_PROP_RANGE:
        lv_arc_set_range(obj, le32(data), le32(data + 4));
        return true;
    case SYS_SCREEN_PROP_INDICATOR_COLOR:
        style_set(obj, LV_STYLE_ARC_COLOR, LV_PART_INDICATOR, KIND_COLOR, data, len);
        return true;
    case SYS_SCREEN_PROP_BG_COLOR:
        style_set(obj, LV_STYLE_ARC_COLOR, LV_PART_MAIN, KIND_COLOR, data, len);
        return true;
    default:
        return false;
    }
}

/**
 * @brief A LED's own: VALUE (the brightness, clamped to 0 .. 255, then by LVGL to its dimmest), INDICATOR_COLOR
 * (its light; empty: the theme's primary).
 * @param obj The LED
 * @param prop sys_screen_prop_e
 * @param data The value, little-endian
 * @param len Its bytes
 * @return true when the property is the LED's own, else false
 */
static bool led_set(lv_obj_t *obj, sys_screen_prop_e prop, const uint8_t *data, uint32_t len)
{
    switch (prop) {
    case SYS_SCREEN_PROP_VALUE: {
        const int32_t value = le32(data);
        lv_led_set_brightness(obj, (uint8_t)(value < 0 ? 0 : value > UINT8_MAX ? UINT8_MAX : value));
        return true;
    }
    case SYS_SCREEN_PROP_INDICATOR_COLOR:
        lv_led_set_color(obj, color_or_primary(obj, data, len));
        return true;
    default:
        return false;
    }
}

/* ---- a chart ---- */

/** @brief The chart's own heights: LVGL's points are whole numbers, so a value is its part of the scale in these */
#define CHART_HEIGHT 10000
/** @brief The font of the texts at its axes, and the room between a text and the lines */
#define CHART_FONT (&lv_font_montserrat_12)
#define CHART_GAP  4
/** @brief The narrowest content with a text in the middle of the time axis too */
#define CHART_WIDE 140

/** @brief A chart's lines at most */
#define CHART_LINES 2u

/** @brief What a chart is beside LVGL's: its user data, in LVGL's pool as long as the chart */
typedef struct {
    lv_chart_series_t *series[CHART_LINES]; /**< By line; the second NULL until its first value */
    sys_screen_ring_t ring[CHART_LINES];
    sys_screen_scale_t scale[CHART_LINES];
    float now[CHART_LINES];                 /**< The last values, NAN before the first */
    lv_color_t color2;                      /**< The second line's, also before it is there */
    int32_t range[2];
    lv_timer_t *timer;                      /**< Takes the points while a time is shown, else NULL */
    uint16_t span_s;
    bool fit;
    bool axes;
    bool one_scale;
    bool no_room;                           /**< The pool had none for the second line: reported once, until the points change */
} chart_t;

/** @brief The lines there are. */
static uint8_t chart_lines(const chart_t *c)
{
    return c->series[1] != NULL ? 2u : 1u;
}

/** @brief Whether the second line has a scale of its own, at the right. */
static bool chart_two_scales(const chart_t *c)
{
    return c->series[1] != NULL && c->fit && !c->one_scale;
}

/** @brief The parts there is room for: each about two lines of its text high */
static uint8_t chart_parts(lv_obj_t *obj)
{
    const int32_t n = lv_obj_get_content_height(obj) / (2 * lv_font_get_line_height(CHART_FONT));
    return (uint8_t)LV_CLAMP(2, n, 5);
}

/** @brief The room a scale's texts take beside the lines. */
static int32_t scale_room(const sys_screen_scale_t *scale)
{
    int32_t widest = 0;
    for (uint8_t i = 0u; i <= scale->parts; i++) {
        char text[SYS_SCREEN_CHART_TEXT];
        sys_screen_scale_text(scale, i, text);
        widest = LV_MAX(widest, lv_text_get_width(text, (uint32_t)strlen(text), CHART_FONT, 0));
    }
    return widest + 2 * CHART_GAP;
}

/** @brief Makes room for the axes' texts at the left, the right and below (the theme's room again without them). */
static void chart_pad(lv_obj_t *obj, const chart_t *c)
{
    if (!c->axes || !chart_two_scales(c)) {
        lv_obj_remove_local_style_prop(obj, LV_STYLE_PAD_RIGHT, LV_PART_MAIN);
    } else {
        const int32_t right = scale_room(&c->scale[1]);
        if (lv_obj_get_style_pad_right(obj, LV_PART_MAIN) != right) {
            lv_obj_set_style_pad_right(obj, right, LV_PART_MAIN);
        }
    }
    if (!c->axes) {
        lv_obj_remove_local_style_prop(obj, LV_STYLE_PAD_LEFT, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(obj, LV_STYLE_PAD_BOTTOM, LV_PART_MAIN);
        return;
    }
    const int32_t line = lv_font_get_line_height(CHART_FONT);
    const int32_t left = scale_room(&c->scale[0]), below = c->span_s != 0u ? line + CHART_GAP : line / 2 + CHART_GAP;
    if (lv_obj_get_style_pad_left(obj, LV_PART_MAIN) != left) {
        lv_obj_set_style_pad_left(obj, left, LV_PART_MAIN);
    }
    if (lv_obj_get_style_pad_bottom(obj, LV_PART_MAIN) != below) {
        lv_obj_set_style_pad_bottom(obj, below, LV_PART_MAIN);
    }
}

/** @brief Every point of line `n` at its height in the line's scale. */
static void line_heights(lv_obj_t *obj, const chart_t *c, uint8_t n)
{
    const sys_screen_ring_t *ring = &c->ring[n];
    const sys_screen_scale_t *scale = &c->scale[n];
    const float high = scale->max - scale->min;
    int32_t *y = lv_chart_get_series_y_array(obj, c->series[n]);
    for (uint16_t i = 0u; i < ring->count; i++) {
        const float v = ring->at[i];
        const float part = high > 0.0f ? (v - scale->min) / high : 0.0f;
        /* A value past a fixed range is held just outside, where the chart cuts it off */
        y[i] = isfinite(v) ? (int32_t)(LV_CLAMP(-1.0f, part, 2.0f) * CHART_HEIGHT) : LV_CHART_POINT_NONE;
    }
    lv_chart_set_x_start_point(obj, c->series[n], ring->head);
}

/** @brief The scales as the points and the settings are now, every point at its height in them, and the lines across. */
static void chart_scale(lv_obj_t *obj, chart_t *c)
{
    const bool two = chart_two_scales(c);
    const uint8_t lines = chart_lines(c);
    if (!c->fit || !sys_screen_scale_fit(c->ring, two ? 1u : lines, chart_parts(obj), &c->scale[0])) {
        c->scale[0] = (sys_screen_scale_t){(float)c->range[0], (float)c->range[1], c->axes ? 4u : 2u};
    }
    if (!two || !sys_screen_scale_match(&c->ring[1], c->scale[0].parts, &c->scale[1])) {
        c->scale[1] = c->scale[0];
    }
    for (uint8_t n = 0u; n < lines; n++) {
        line_heights(obj, c, n);
    }
    lv_chart_set_div_line_count(obj, c->scale[0].parts + 1u, 5u);
    chart_pad(obj, c);
    lv_chart_refresh(obj);
}

/** @brief The timer of a chart that shows a time: the values now are its next points. */
static void on_chart_step(lv_timer_t *timer)
{
    lv_obj_t *obj = lv_timer_get_user_data(timer);
    chart_t *c = lv_obj_get_user_data(obj);
    bool any = false;
    for (uint8_t n = 0u; n < chart_lines(c); n++) {
        if (isfinite(c->now[n])) {
            sys_screen_ring_add(&c->ring[n], c->now[n]);
            any = true;
        }
    }
    if (any) {
        chart_scale(obj, c);
    }
}

/** @brief Starts anew, with a timer when a time is shown: the points there are were as far apart as before. */
static void chart_restart(lv_obj_t *obj, chart_t *c)
{
    for (uint8_t n = 0u; n < chart_lines(c); n++) {
        sys_screen_ring_clear(&c->ring[n]);
    }
    if (c->timer != NULL) {
        lv_timer_delete(c->timer);
        c->timer = NULL;
    }
    /* A time's line has no dots: its points are when the chart looked, not when a value came */
    if (c->span_s != 0u) {
        c->timer = lv_timer_create(on_chart_step, sys_screen_chart_step_ms(c->span_s, c->ring[0].count), obj);
        lv_obj_set_style_size(obj, 0, 0, LV_PART_INDICATOR);
    } else {
        lv_obj_remove_local_style_prop(obj, LV_STYLE_WIDTH, LV_PART_INDICATOR);
        lv_obj_remove_local_style_prop(obj, LV_STYLE_HEIGHT, LV_PART_INDICATOR);
    }
    chart_scale(obj, c);
}

/** @brief Gives each line `count` places for points, empty ones; nothing changes when the pool has no room. */
static void chart_points(lv_obj_t *obj, chart_t *c, uint16_t count)
{
    count = count == 0u ? 1u : count;
    if (count == c->ring[0].count) {
        return;
    }
    const uint8_t lines = chart_lines(c);
    float *at[CHART_LINES] = {0};
    for (uint8_t n = 0u; n < lines; n++) {
        at[n] = lv_malloc(count * sizeof(*at[n]));
        if (at[n] == NULL) {
            lv_free(at[0]);
            return;
        }
    }
    for (uint8_t n = 0u; n < lines; n++) {
        lv_free(c->ring[n].at);
        c->ring[n] = (sys_screen_ring_t){.at = at[n], .count = count};
    }
    c->no_room = false;
    lv_chart_set_point_count(obj, count);
    chart_restart(obj, c);
}

/** @brief The second line, made at its first value; false when the pool has no room for it. */
static bool chart_second(lv_obj_t *obj, chart_t *c)
{
    if (c->series[1] != NULL) {
        return true;
    }
    if (c->no_room) {
        return false;
    }
    const uint16_t count = c->ring[0].count;
    /* LVGL stops the board when it gets no memory for a series: asked for first, its own few bytes too */
    err_h err = sys_render_pool_check(count * (sizeof(float) + sizeof(int32_t)) + 128u);
    float *at = err == NULL ? lv_malloc(count * sizeof(*at)) : NULL;
    if (at == NULL) {
        c->no_room = true;
        if (err != NULL) {
            err_report(err);
        }
        return false;
    }
    c->series[1] = lv_chart_add_series(obj, c->color2, LV_CHART_AXIS_PRIMARY_Y);
    if (c->series[1] == NULL) {
        lv_free(at);
        c->no_room = true;
        return false;
    }
    c->ring[1] = (sys_screen_ring_t){.at = at, .count = count};
    sys_screen_ring_clear(&c->ring[1]);
    chart_scale(obj, c);
    return true;
}

/** @brief A value of line `n`: its next point, or with a time shown what the next points take. */
static void chart_sample(lv_obj_t *obj, chart_t *c, uint8_t n, const uint8_t *data)
{
    if (n != 0u && !chart_second(obj, c)) {
        return;
    }
    memcpy(&c->now[n], data, sizeof(c->now[n]));
    if (c->span_s == 0u) {
        sys_screen_ring_add(&c->ring[n], c->now[n]);
        chart_scale(obj, c);
    }
}

/** @brief LV_EVENT_DELETE of a chart: what it is beside LVGL's goes. */
static void on_chart_delete(lv_event_t *e)
{
    chart_t *c = lv_event_get_user_data(e);
    if (c->timer != NULL) {
        lv_timer_delete(c->timer);
    }
    lv_free(c->ring[0].at);
    lv_free(c->ring[1].at);
    lv_free(c);
}

/** @brief LV_EVENT_SIZE_CHANGED of a chart: another height has room for other parts. */
static void on_chart_size(lv_event_t *e)
{
    chart_scale(lv_event_get_target(e), lv_event_get_user_data(e));
}

/** @brief A text of an axis in `color`, `align`ed in the box from (x1, y1) as wide as `w`. */
static void axis_text(lv_layer_t *layer, lv_color_t color, const char *text, int32_t x1, int32_t y1, int32_t w, lv_text_align_t align)
{
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.font = CHART_FONT;
    dsc.color = color;
    dsc.opa = LV_OPA_70;
    dsc.align = align;
    dsc.text = text;
    dsc.text_local = 1;
    const lv_area_t box = {x1, y1, x1 + w - 1, y1 + lv_font_get_line_height(CHART_FONT) - 1};
    lv_draw_label(layer, &dsc, &box);
}

/** @brief LV_EVENT_DRAW_POST of a chart: the texts at its axes. */
static void on_chart_draw(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    const chart_t *c = lv_event_get_user_data(e);
    if (!c->axes) {
        return;
    }
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t outer, in;
    lv_obj_get_coords(obj, &outer);
    lv_obj_get_content_coords(obj, &in);
    const int32_t line = lv_font_get_line_height(CHART_FONT), w = lv_area_get_width(&in), h = lv_area_get_height(&in);
    char text[SYS_SCREEN_CHART_TEXT];
    const lv_color_t color = lv_obj_get_style_text_color(obj, LV_PART_MAIN);
    /* Two scales are told apart by the colours of their lines */
    const bool two = chart_two_scales(c);
    for (uint8_t i = 0u; i <= c->scale[0].parts; i++) {
        const int32_t y = in.y2 - h * i / c->scale[0].parts - line / 2;
        sys_screen_scale_text(&c->scale[0], i, text);
        axis_text(layer, two ? lv_chart_get_series_color(obj, c->series[0]) : color, text, outer.x1, y, in.x1 - outer.x1 - CHART_GAP, LV_TEXT_ALIGN_RIGHT);
        if (two) {
            sys_screen_scale_text(&c->scale[1], i, text);
            axis_text(layer, c->color2, text, in.x2 + 1 + CHART_GAP, y, outer.x2 - in.x2 - CHART_GAP, LV_TEXT_ALIGN_LEFT);
        }
    }
    if (c->span_s == 0u) {
        return;
    }
    const int32_t y = in.y2 + CHART_GAP / 2;
    sys_screen_ago_text((float)c->span_s, text);
    axis_text(layer, color, text, in.x1, y, w, LV_TEXT_ALIGN_LEFT);
    if (w >= CHART_WIDE) {
        sys_screen_ago_text((float)c->span_s / 2.0f, text);
        axis_text(layer, color, text, in.x1, y, w, LV_TEXT_ALIGN_CENTER);
    }
    sys_screen_ago_text(0.0f, text);
    axis_text(layer, color, text, in.x1, y, w, LV_TEXT_ALIGN_RIGHT);
}

/**
 * @brief A line chart with its first series, in the theme's primary, and what it is beside LVGL's.
 * @param parent The parent's object
 * @return The chart, NULL when none was made (or something of it)
 */
static lv_obj_t *chart_create(lv_obj_t *parent)
{
    chart_t *c = lv_malloc_zeroed(sizeof(*c));
    float *at = lv_malloc(SYS_SCREEN_CHART_POINTS * sizeof(*at));
    lv_obj_t *obj = c != NULL && at != NULL ? lv_chart_create(parent) : NULL;
    lv_chart_series_t *series = obj != NULL ? lv_chart_add_series(obj, lv_theme_get_color_primary(obj), LV_CHART_AXIS_PRIMARY_Y) : NULL;
    if (series == NULL) {
        if (obj != NULL) {
            lv_obj_delete(obj);
        }
        lv_free(at);
        lv_free(c);
        return NULL;
    }
    *c = (chart_t){
        .series = {series},
        .ring = {{.at = at, .count = SYS_SCREEN_CHART_POINTS}},
        .now = {NAN, NAN},
        .color2 = lv_theme_get_color_secondary(obj),
        .range = {0, 100},
    };
    lv_obj_set_user_data(obj, c);
    lv_obj_add_event_cb(obj, on_chart_delete, LV_EVENT_DELETE, c);
    lv_obj_add_event_cb(obj, on_chart_size, LV_EVENT_SIZE_CHANGED, c);
    lv_obj_add_event_cb(obj, on_chart_draw, LV_EVENT_DRAW_POST, c);
    lv_chart_set_point_count(obj, SYS_SCREEN_CHART_POINTS);
    lv_chart_set_axis_range(obj, LV_CHART_AXIS_PRIMARY_Y, 0, CHART_HEIGHT);
    chart_restart(obj, c);
    return obj;
}

/**
 * @brief A chart's own: SAMPLE and SAMPLE_2, RANGE, POINTS, SPAN, FIT, AXES, ONE_SCALE, INDICATOR_COLOR and
 * INDICATOR_COLOR_2 (its lines; empty: the theme's primary and secondary).
 * @param obj The chart
 * @param prop sys_screen_prop_e
 * @param data The value, little-endian
 * @param len Its bytes
 * @return true when the property is the chart's own, else false
 */
static bool chart_set(lv_obj_t *obj, sys_screen_prop_e prop, const uint8_t *data, uint32_t len)
{
    chart_t *c = lv_obj_get_user_data(obj);
    switch (prop) {
    case SYS_SCREEN_PROP_SAMPLE:
    case SYS_SCREEN_PROP_SAMPLE_2:
        chart_sample(obj, c, prop == SYS_SCREEN_PROP_SAMPLE ? 0u : 1u, data);
        return true;
    case SYS_SCREEN_PROP_RANGE:
        c->range[0] = le32(data);
        c->range[1] = le32(data + 4);
        break;
    case SYS_SCREEN_PROP_POINTS:
        chart_points(obj, c, (uint16_t)le16(data));
        return true;
    case SYS_SCREEN_PROP_SPAN:
        if (c->span_s != (uint16_t)le16(data)) {
            c->span_s = (uint16_t)le16(data);
            chart_restart(obj, c);
        }
        return true;
    case SYS_SCREEN_PROP_FIT:
        c->fit = data[0] != 0u;
        break;
    case SYS_SCREEN_PROP_AXES:
        c->axes = data[0] != 0u;
        break;
    case SYS_SCREEN_PROP_ONE_SCALE:
        c->one_scale = data[0] != 0u;
        break;
    case SYS_SCREEN_PROP_INDICATOR_COLOR_2:
        c->color2 = len == 0u ? lv_theme_get_color_secondary(obj) : lv_color_hex((uint32_t)le32(data));
        if (c->series[1] != NULL) {
            lv_chart_set_series_color(obj, c->series[1], c->color2);
        }
        return true;
    case SYS_SCREEN_PROP_INDICATOR_COLOR:
        lv_chart_set_series_color(obj, c->series[0], color_or_primary(obj, data, len));
        return true;
    default:
        return false;
    }
    chart_scale(obj, c);
    return true;
}

/** @brief The types by sys_screen_type_e (a screen and a container have only the shared properties) */
static const widget_t k_widgets[SYS_SCREEN_TYPE_LAST + 1] = {
    [SYS_SCREEN_TYPE_SCREEN]    = {.create = plain_create},
    [SYS_SCREEN_TYPE_CONTAINER] = {.create = plain_create},
    [SYS_SCREEN_TYPE_LABEL]     = {.create = lv_label_create, .set = label_set},
    [SYS_SCREEN_TYPE_BAR]       = {.create = lv_bar_create, .set = bar_set},
    [SYS_SCREEN_TYPE_ARC]       = {.create = arc_create, .set = arc_set},
    [SYS_SCREEN_TYPE_LED]       = {.create = lv_led_create, .set = led_set},
    [SYS_SCREEN_TYPE_CHART]     = {.create = chart_create, .set = chart_set},
};

/* ---- the driver ------------------------------------------------------------------------------------------------ */

/**
 * @brief LV_EVENT_DELETE of an object: its slot is free.
 * @param e The event; its user data is the object's ID
 */
static void on_delete(lv_event_t *e)
{
    sys_screen_engine_deleted((uint8_t)(uintptr_t)lv_event_get_user_data(e));
}

/**
 * @brief LV_EVENT_DELETE of the display's initial blank screen (on display reset).
 * @param e Unused
 */
static void on_blank_delete(lv_event_t *e)
{
    (void)e;
    s_blank = NULL;
}

/**
 * @brief sys_screen_driver_t.create: the LVGL object of a type, by k_widgets (a screen: an object with no
 * parent), tied to its ID by the callback of its deletion.
 * @param type sys_screen_type_e, checked already
 * @param parent The parent's object, NULL for a screen
 * @param id The object's ID
 * @return The object, NULL when none was made
 */
static void *drv_create(sys_screen_type_e type, void *parent, uint8_t id)
{
    lv_obj_t *obj = k_widgets[type].create((lv_obj_t *)parent);
    if (obj != NULL) {
        lv_obj_add_event_cb(obj, on_delete, LV_EVENT_DELETE, (void *)(uintptr_t)id);
    }
    return obj;
}

/**
 * @brief sys_screen_driver_t.destroy: switches back to the display's blank screen when deleting the active
 * screen, then deletes the object and its children, each with its LV_EVENT_DELETE.
 * @param obj The object
 */
static void drv_destroy(void *obj)
{
    if ((lv_obj_t *)obj == lv_screen_active() && s_blank != NULL) {
        lv_screen_load(s_blank);
    }
    lv_obj_delete((lv_obj_t *)obj);
}

/**
 * @brief sys_screen_driver_t.set: the property by the object's type (its own, else a shared one); a colour or
 * the font is a local style of the object (len 0 removes it to restore the engine's default or inherited
 * value); the value is checked already.
 * @param obj The screen or the widget
 * @param type sys_screen_type_e
 * @param prop sys_screen_prop_e
 * @param data The value, little-endian
 * @param len Its bytes (0 resets size, colours or font)
 */
static void drv_set(void *obj, sys_screen_type_e type, sys_screen_prop_e prop, const void *data, uint32_t len)
{
    lv_obj_t *o = (lv_obj_t *)obj;
    const widget_t *w = &k_widgets[type];
    if (w->set == NULL || !w->set(o, prop, data, len)) {
        shared_set(o, prop, data, len);
    }
}

/**
 * @brief sys_screen_driver_t.show: loads the screen on the display, remembering the display's initial blank
 * screen.
 * @param obj The screen
 */
static void drv_show(void *obj)
{
    if (s_blank == NULL) {
        lv_obj_t *cur = lv_screen_active();
        if (cur != NULL && cur != (lv_obj_t *)obj) {
            s_blank = cur;
            lv_obj_add_event_cb(s_blank, on_blank_delete, LV_EVENT_DELETE, NULL);
        }
    }
    lv_screen_load((lv_obj_t *)obj);
}

const sys_screen_driver_t sys_screen_driver = {
    .create = drv_create,
    .destroy = drv_destroy,
    .set = drv_set,
    .show = drv_show,
};
