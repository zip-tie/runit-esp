/**
 * @file sys_screen_props.c
 * @brief What each widget type has and what each property takes (sys_screen_props.h): the tables
 *        sys_screen checks a set by, and the byte size of a property's value for whoever packs one
 *        (sys_screen_prop_size).
 */
#include "sys_screen_props.h"

/** @brief The largest colour, 0xRRGGBB */
#define COLOR_MAX 0xFFFFFFu

/** @brief The bytes the engine takes from its pool for a chart's point: its value (an f32) and its height (an i32), of two lines */
#define POINT_BYTES 16u

/** @brief A property's bit in a type's set of properties */
#define P(name) (1u << SYS_SCREEN_PROP_##name)

_Static_assert(SYS_SCREEN_PROP_LAST < 32, "a type's properties are the bits of a u32");

/** @brief The properties every widget has: its place, its size, whether it is shown */
#define P_WIDGET (P(X) | P(Y) | P(WIDTH) | P(HEIGHT) | P(VISIBLE))

/** @brief The properties of each type: a new widget is a row here and one of the engine's table */
const uint32_t sys_screen_type_props[SYS_SCREEN_TYPE_LAST + 1] = {
    [SYS_SCREEN_TYPE_SCREEN]    = P(TEXT_COLOR) | P(BG_COLOR) | P(FONT),
    [SYS_SCREEN_TYPE_CONTAINER] = P_WIDGET | P(TEXT_COLOR) | P(BG_COLOR) | P(BORDER_COLOR) | P(FONT) | P(RADIUS) |
                                  P(BORDER_WIDTH),
    [SYS_SCREEN_TYPE_LABEL]     = P_WIDGET | P(TEXT) | P(TEXT_COLOR) | P(BG_COLOR) | P(FONT),
    [SYS_SCREEN_TYPE_BAR]       = P_WIDGET | P(VALUE) | P(RANGE) | P(BG_COLOR) | P(INDICATOR_COLOR),
    [SYS_SCREEN_TYPE_ARC]       = P_WIDGET | P(VALUE) | P(RANGE) | P(BG_COLOR) | P(INDICATOR_COLOR),
    [SYS_SCREEN_TYPE_LED]       = P_WIDGET | P(VALUE) | P(INDICATOR_COLOR),
    [SYS_SCREEN_TYPE_CHART]     = P_WIDGET | P(SAMPLE) | P(RANGE) | P(POINTS) | P(SPAN) | P(FIT) | P(AXES) |
                                  P(BG_COLOR) | P(BORDER_COLOR) | P(INDICATOR_COLOR) | P(SAMPLE_2) |
                                  P(INDICATOR_COLOR_2) | P(ONE_SCALE),
};

/**
 * @brief The properties, by sys_screen_prop_e: a new one is a row here, its bit in the types that have it
 * and a case of the engine's set.
 */
const sys_screen_prop_def_t sys_screen_props[SYS_SCREEN_PROP_LAST + 1] = {
    [SYS_SCREEN_PROP_X]               = {.size = 2u},
    [SYS_SCREEN_PROP_Y]               = {.size = 2u},
    [SYS_SCREEN_PROP_WIDTH]           = {.size = 2u, .reset = true},
    [SYS_SCREEN_PROP_HEIGHT]          = {.size = 2u, .reset = true},
    [SYS_SCREEN_PROP_TEXT]            = {.size = 0u},
    [SYS_SCREEN_PROP_VALUE]           = {.size = 4u},
    [SYS_SCREEN_PROP_TEXT_COLOR]      = {.size = 4u, .reset = true, .max = COLOR_MAX},
    [SYS_SCREEN_PROP_BG_COLOR]        = {.size = 4u, .reset = true, .max = COLOR_MAX},
    [SYS_SCREEN_PROP_BORDER_COLOR]    = {.size = 4u, .reset = true, .max = COLOR_MAX},
    [SYS_SCREEN_PROP_INDICATOR_COLOR] = {.size = 4u, .reset = true, .max = COLOR_MAX},
    [SYS_SCREEN_PROP_FONT]            = {.size = 1u, .reset = true, .max = SYS_SCREEN_FONT_LAST},
    [SYS_SCREEN_PROP_RANGE]           = {.size = 8u},
    [SYS_SCREEN_PROP_POINTS]          = {.size = 2u, .pool = POINT_BYTES},
    [SYS_SCREEN_PROP_RADIUS]          = {.size = 2u, .reset = true, .max = SYS_SCREEN_RADIUS_ROUND},
    [SYS_SCREEN_PROP_BORDER_WIDTH]    = {.size = 2u, .reset = true, .max = INT16_MAX},
    [SYS_SCREEN_PROP_VISIBLE]         = {.size = 1u, .max = 1u},
    [SYS_SCREEN_PROP_SAMPLE]          = {.size = 4u, .real = true},
    [SYS_SCREEN_PROP_SPAN]            = {.size = 2u},
    [SYS_SCREEN_PROP_FIT]             = {.size = 1u, .max = 1u},
    [SYS_SCREEN_PROP_AXES]            = {.size = 1u, .max = 1u},
    [SYS_SCREEN_PROP_SAMPLE_2]        = {.size = 4u, .real = true},
    [SYS_SCREEN_PROP_INDICATOR_COLOR_2] = {.size = 4u, .reset = true, .max = COLOR_MAX},
    [SYS_SCREEN_PROP_ONE_SCALE]       = {.size = 1u, .max = 1u},
};

bool sys_screen_prop_size(sys_screen_prop_e prop, uint8_t *out)
{
    if (prop < 1u || prop > SYS_SCREEN_PROP_LAST) {
        return false;
    }
    *out = sys_screen_props[prop].size;
    return true;
}

bool sys_screen_prop_is_float(sys_screen_prop_e prop)
{
    return prop <= SYS_SCREEN_PROP_LAST && sys_screen_props[prop].real;
}
