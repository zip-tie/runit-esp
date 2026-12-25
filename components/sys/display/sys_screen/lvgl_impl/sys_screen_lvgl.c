/**
 * @file sys_screen_lvgl.c
 * @brief The objects' engine on LVGL 9.3: sys_screen_driver. A widget type is a row of k_widgets (how it is
 *        made, the properties of its own); the properties every object shares are set here once. Every object
 *        gets a callback on LV_EVENT_DELETE with its ID as the event's user data, which frees its slot. Called
 *        only under the render lock. Not tested on the host.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "lvgl.h"

#include "sys_screen.h"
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
    bool (*set)(lv_obj_t *obj, uint8_t prop, const uint8_t *data, uint32_t len);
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
typedef enum {
    KIND_NUM,    /**< an i16 (a coordinate, a size, an opacity) */
    KIND_COLOR,  /**< a u32 0xRRGGBB */
    KIND_FONT,   /**< a sys_screen_font_e of one byte */
} kind_e;

/**
 * @brief Sets local style `prop` of `obj` at `sel`, only when it differs (LVGL refreshes the object on every
 * set); 0 bytes remove it, restoring the theme's or the inherited value.
 * @param obj The LVGL object
 * @param prop LV_STYLE_*
 * @param sel Style selector (part)
 * @param kind kind_e of the value
 * @param data The value, little-endian
 * @param len Its bytes, 0 to remove
 */
static void style_set(lv_obj_t *obj, lv_style_prop_t prop, lv_style_selector_t sel, uint8_t kind, const uint8_t *data,
                      uint32_t len)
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
    uint8_t kind;  // kind_e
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
static void shared_set(lv_obj_t *obj, uint8_t prop, const uint8_t *data, uint32_t len)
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
static bool label_set(lv_obj_t *obj, uint8_t prop, const uint8_t *data, uint32_t len)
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
static bool bar_set(lv_obj_t *obj, uint8_t prop, const uint8_t *data, uint32_t len)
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
static bool arc_set(lv_obj_t *obj, uint8_t prop, const uint8_t *data, uint32_t len)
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
static bool led_set(lv_obj_t *obj, uint8_t prop, const uint8_t *data, uint32_t len)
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

/**
 * @brief A line chart with its one series, in the theme's primary.
 * @param parent The parent's object
 * @return The chart, NULL when none was made (or its series)
 */
static lv_obj_t *chart_create(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_chart_create(parent);
    if (obj != NULL &&
        lv_chart_add_series(obj, lv_theme_get_color_primary(obj), LV_CHART_AXIS_PRIMARY_Y) == NULL) {
        lv_obj_delete(obj);
        obj = NULL;
    }
    return obj;
}

/**
 * @brief A chart's own: VALUE (its next point), RANGE (the primary Y axis), POINTS, INDICATOR_COLOR (its line;
 * empty: the theme's primary).
 * @param obj The chart
 * @param prop sys_screen_prop_e
 * @param data The value, little-endian
 * @param len Its bytes
 * @return true when the property is the chart's own, else false
 */
static bool chart_set(lv_obj_t *obj, uint8_t prop, const uint8_t *data, uint32_t len)
{
    lv_chart_series_t *series = lv_chart_get_series_next(obj, NULL);
    switch (prop) {
    case SYS_SCREEN_PROP_VALUE:
        lv_chart_set_next_value(obj, series, le32(data));
        return true;
    case SYS_SCREEN_PROP_RANGE:
        lv_chart_set_axis_range(obj, LV_CHART_AXIS_PRIMARY_Y, le32(data), le32(data + 4));
        return true;
    case SYS_SCREEN_PROP_POINTS:
        lv_chart_set_point_count(obj, (uint16_t)le16(data));
        return true;
    case SYS_SCREEN_PROP_INDICATOR_COLOR:
        lv_chart_set_series_color(obj, series, color_or_primary(obj, data, len));
        return true;
    default:
        return false;
    }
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
static void *drv_create(uint8_t type, void *parent, uint8_t id)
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
static void drv_set(void *obj, uint8_t type, uint8_t prop, const void *data, uint32_t len)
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
