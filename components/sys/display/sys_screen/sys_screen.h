/**
 * @file sys_screen.h
 * @brief sys_screen: LVGL screens and widgets made at run time on the render adapter (sys_render), each
 *        under an ID given from above (1 .. CONFIG_SYS_SCREEN_OBJECTS_MAX), a slot of one static table.
 *        Every call takes the render lock. The engine is reached only through sys_screen_driver
 *        (sys_screen_interface.h). Its remote commands are under MODULE_ID_SCREEN
 *        (router/sys_screen_router.h).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "errors.h"
#include "sys_screen_errors.h"
#include "sys_screen_id.h"
#include "utils.h"

/** @brief A widget's type. Wire format: never renumber. */
//#ref-enum @alias Widget type
typedef enum sys_screen_type_e : uint8_t {
    SYS_SCREEN_TYPE_SCREEN    = 0, //@alias Screen @description A screen: a top object with no parent, shown by SHOW
    SYS_SCREEN_TYPE_CONTAINER = 1, //@alias Container @description A plain object that holds others
    SYS_SCREEN_TYPE_LABEL     = 2, //@alias Label @description A text
    SYS_SCREEN_TYPE_BAR       = 3, //@alias Bar @description A value in its range shown as a filled bar
    SYS_SCREEN_TYPE_ARC       = 4, //@alias Arc @description A value in its range shown as a filled arc, a gauge
    SYS_SCREEN_TYPE_LED       = 5, //@alias LED @description A light of a colour and a brightness
    SYS_SCREEN_TYPE_CHART     = 6, //@alias Chart @description The last values as a line, each value the next point
} sys_screen_type_e;

/** @brief The last member of sys_screen_type_e: the types are 0 .. this */
#define SYS_SCREEN_TYPE_LAST SYS_SCREEN_TYPE_CHART

/**
 * @brief An object's property (SCREEN_OP_SET): its value is the bytes after the head, packed, little-endian.
 * A colour is a u32 0xRRGGBB. Width, height, colours, font, radius and border width take 0 bytes to reset
 * back to the engine's default (or inherited). Wire format: never renumber.
 */
//#ref-enum @alias Widget property
typedef enum sys_screen_prop_e : uint8_t {
    SYS_SCREEN_PROP_X               = 1,  //@alias X @description i16 x: in its parent, px; every widget
    SYS_SCREEN_PROP_Y               = 2,  //@alias Y @description i16 y: in its parent, px; every widget
    SYS_SCREEN_PROP_WIDTH           = 3,  //@alias Width @description i16 w (or empty to reset): px; every widget
    SYS_SCREEN_PROP_HEIGHT          = 4,  //@alias Height @description i16 h (or empty to reset): px; every widget
    SYS_SCREEN_PROP_TEXT            = 5,  //@alias Text @description UTF-8 bytes, no NUL, up to CONFIG_SYS_SCREEN_TEXT_MAX; a label
    SYS_SCREEN_PROP_VALUE           = 6,  //@alias Value @description i32: a bar's and an arc's in their range (the engine clamps), a LED's brightness 0..255 (the engine clamps to its dimmest)
    SYS_SCREEN_PROP_TEXT_COLOR      = 7,  //@alias Text colour @description u32 0xRRGGBB (or empty to reset), inherited; a screen, a container, a label
    SYS_SCREEN_PROP_BG_COLOR        = 8,  //@alias Background @description u32 0xRRGGBB (or empty to reset), opaque; a screen, a container, a label, a chart, a bar's and an arc's track
    SYS_SCREEN_PROP_BORDER_COLOR    = 9,  //@alias Border colour @description u32 0xRRGGBB (or empty to reset); a container, a chart
    SYS_SCREEN_PROP_INDICATOR_COLOR = 10, //@alias Indicator colour @description u32 0xRRGGBB (or empty to reset): a bar's and an arc's filled part, a LED's light, a chart's line
    SYS_SCREEN_PROP_FONT            = 11, //@alias Font @description u8 sys_screen_font_e (or empty to reset), inherited; a screen, a container, a label
    SYS_SCREEN_PROP_RANGE           = 12, //@alias Range @description i32 min, i32 max: a bar's and an arc's value, a chart's height while its scale does not fit the values; 0..100 until set
    SYS_SCREEN_PROP_POINTS          = 13, //@alias Points @description u16, the points a chart shows (0 is 1); 10 until set; each takes 8 bytes of the pool for each line
    SYS_SCREEN_PROP_RADIUS          = 14, //@alias Radius @description i16 px of the corners (or empty to reset), 0 .. SYS_SCREEN_RADIUS_ROUND; a container
    SYS_SCREEN_PROP_BORDER_WIDTH    = 15, //@alias Border width @description i16 px (or empty to reset), not negative; a container
    SYS_SCREEN_PROP_VISIBLE         = 16, //@alias Visible @description u8: 1 shown (until set), 0 hidden with everything inside it; every widget
    SYS_SCREEN_PROP_SAMPLE          = 17, //@alias Sample @description f32: a chart's value now, its next point; with a time shown the chart takes its points itself, and the value holds until the next
    SYS_SCREEN_PROP_SPAN            = 18, //@alias Time shown @description u16 s: the time a chart shows, its points as far apart in time; 0 (until set): a point for each value
    SYS_SCREEN_PROP_FIT             = 19, //@alias Fit the scale @description u8: 1 a chart's scale fits the values it shows, in round numbers; 0 (until set) it is its range
    SYS_SCREEN_PROP_AXES            = 20, //@alias Axes @description u8: 1 a chart has its values at the left and, with a time shown, the time below; 0 (until set) lines alone
    SYS_SCREEN_PROP_SAMPLE_2        = 21, //@alias Second sample @description f32: a chart's second value now, as SAMPLE; its line is there from the first one on
    SYS_SCREEN_PROP_INDICATOR_COLOR_2 = 22, //@alias Second indicator colour @description u32 0xRRGGBB (or empty to reset): a chart's second line
    SYS_SCREEN_PROP_ONE_SCALE       = 23, //@alias One scale @description u8: 1 a chart's lines share the scale that fits them; 0 (until set) the second has its own, its values at the right
} sys_screen_prop_e;

/** @brief The last member of sys_screen_prop_e: the properties are 1 .. this */
#define SYS_SCREEN_PROP_LAST SYS_SCREEN_PROP_ONE_SCALE

/**
 * @brief The SYS_SCREEN_PROP_RADIUS value that rounds the corners fully: a circle when the width and the
 * height are equal, else a pill.
 */
#define SYS_SCREEN_RADIUS_ROUND 0x7FFF

/**
 * @brief A text's font (SYS_SCREEN_PROP_FONT): the engine's fonts built into the image. Wire format: never
 * renumber.
 */
//#ref-enum @alias Font
typedef enum sys_screen_font_e {
    SYS_SCREEN_FONT_12 = 0, //@alias 12 px @description Montserrat 12, a line of 15 px
    SYS_SCREEN_FONT_14 = 1, //@alias 14 px @description Montserrat 14, a line of 16 px: the theme's
    SYS_SCREEN_FONT_16 = 2, //@alias 16 px @description Montserrat 16, a line of 18 px
    SYS_SCREEN_FONT_24 = 3, //@alias 24 px @description Montserrat 24, a line of 27 px
} sys_screen_font_e;

/** @brief The last member of sys_screen_font_e: the fonts are 0 .. this */
#define SYS_SCREEN_FONT_LAST SYS_SCREEN_FONT_24

/** @brief No object: a screen's parent */
#define SYS_SCREEN_ID_NONE 0u

/** @brief SCREEN_OP_REMOVE and SCREEN_OP_SHOW args, SCREEN_OP_SHOWN's answer: an object's ID */
typedef struct {
    uint8_t id; /**< 1 .. CONFIG_SYS_SCREEN_OBJECTS_MAX */
} __attribute__((packed)) sys_screen_id_t;

/** @brief SCREEN_OP_ADD args: an object, its type and where it goes */
typedef struct {
    uint8_t id;     /**< 1 .. CONFIG_SYS_SCREEN_OBJECTS_MAX, free */
    sys_screen_type_e type;
    uint8_t parent; /**< A widget's: a screen or a widget that exists; a screen's: SYS_SCREEN_ID_NONE */
} __attribute__((packed)) sys_screen_add_t;

/** @brief SCREEN_OP_SET args: the head; the property's value follows it (sys_screen_prop_e) */
typedef struct {
    uint8_t id;              /**< A screen or a widget that exists */
    sys_screen_prop_e prop;  /**< One of the object's type */
} __attribute__((packed)) sys_screen_set_t;

/**
 * @brief The byte size of property `prop`'s value as sys_screen_set takes it: 0 for a text, 1/2/4 for a single
 * packed little-endian number, 8 for RANGE (two i32). Any object's: whether a type has the property is
 * sys_screen_set's to say.
 * @param[in] prop sys_screen_prop_e
 * @param[out] out The value's size in bytes
 * @return false when `prop` is no sys_screen_prop_e
 */
bool sys_screen_prop_size(sys_screen_prop_e prop, uint8_t *out);

/**
 * @brief Whether property `prop`'s number is an f32 (4 bytes); every other number is whole.
 * @param prop sys_screen_prop_e
 * @return true for an f32; false for the others and for no sys_screen_prop_e
 */
bool sys_screen_prop_is_float(sys_screen_prop_e prop);

/**
 * @brief Makes object `id` of `type` and puts it in the table: an empty screen (SYS_SCREEN_TYPE_SCREEN, no parent) or a
 * widget inside `parent` (a screen or a widget).
 * @param id 1 .. CONFIG_SYS_SCREEN_OBJECTS_MAX, free
 * @param type sys_screen_type_e
 * @param parent A widget's: the ID of an object that exists; a screen's: SYS_SCREEN_ID_NONE
 * @return ERR_SCREEN_ID_OUT_OF_RANGE{id, max}, ERR_SCREEN_TYPE_UNKNOWN{id, type}, ERR_SCREEN_PARENT{id, parent},
 *         ERR_SCREEN_ID_TAKEN{id}, the errors of sys_render_pool_check (ERR_RENDER_NOT_INSTALLED,
 *         ERR_RENDER_POOL_BELOW_RESERVE), ERR_SCREEN_CREATE_FAILED{id}, or NULL
 */
MUST_USE err_h sys_screen_add(uint8_t id, sys_screen_type_e type, uint8_t parent);

/**
 * @brief Removes object `id`, a screen or a widget, and every object inside it; their IDs are free again.
 * @param id 1 .. CONFIG_SYS_SCREEN_OBJECTS_MAX
 * @return ERR_SCREEN_ID_OUT_OF_RANGE{id, max}, ERR_SCREEN_NO_OBJECT{id}, or NULL
 */
MUST_USE err_h sys_screen_remove(uint8_t id);

/**
 * @brief Sets property `prop` of object `id` (a screen or a widget) to `data` (the property's value,
 * sys_screen_prop_e). Through the router: the app's layout, look and fixed texts, the program's values
 * (vm_screen_adapter).
 * @param id A screen or a widget that exists
 * @param prop sys_screen_prop_e, one of the object's type
 * @param data The value: packed, little-endian
 * @param len Its bytes: the property's size (0 resets size, colours or font), a text's up to CONFIG_SYS_SCREEN_TEXT_MAX
 * @return ERR_SCREEN_ID_OUT_OF_RANGE{id, max}, ERR_SCREEN_NO_OBJECT{id}, ERR_SCREEN_PROP_UNKNOWN{id, type, prop},
 *         ERR_SCREEN_PROP_LEN{id, prop, len, need}, ERR_SCREEN_PROP_VALUE{id, prop, value, max} (a colour past
 *         0xFFFFFF, a font past SYS_SCREEN_FONT_LAST), ERR_NULL_PTR (no data with a length), the errors of
 *         sys_render_pool_check (what the engine copies: a text's bytes and its NUL, a chart's points), or NULL
 */
MUST_USE err_h sys_screen_set(uint8_t id, sys_screen_prop_e prop, const void *data, uint32_t len);

/**
 * @brief Shows screen `id` on the display.
 * @param id A screen that exists
 * @return ERR_SCREEN_ID_OUT_OF_RANGE{id, max}, ERR_SCREEN_NO_OBJECT{id}, ERR_SCREEN_NOT_A_SCREEN{id}, or NULL
 */
MUST_USE err_h sys_screen_show(uint8_t id);

/**
 * @brief The screen on the display: the last one shown while it exists, else SYS_SCREEN_ID_NONE (none shown yet,
 * or the one shown removed: the display's own blank screen is back).
 * @param[out] out The ID of that screen
 * @return ERR_NULL_PTR, or NULL
 */
MUST_USE err_h sys_screen_shown(sys_screen_id_t *out);
