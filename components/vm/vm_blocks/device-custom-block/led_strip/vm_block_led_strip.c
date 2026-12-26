/**
 * @file vm_block_led_strip.c
 * @brief The LED strip device block (VM_BLK_LED_STRIP): the operations of the LED strip device itself, on the shared engine.
 */
#include "vm_block_led_strip.h"

#include "device_esp_led_strip_ops.h"
#include "utils.h"
#include "vm_block_device.h"

/*
 *            ----------------
 *  ->EN      |              | ->ENO
 *  (->...)   |  LED STRIP   |
 *            ----------------
 *
 *  VM_BLK_LED_STRIP -- the LED strip device's own operations (device_esp_led_strip.md). The strip draws, and runs its
 *  effects, by itself: the block only tells it what to show. The same engine as the contract blocks (vm_block_device.h),
 *  the table of the strip's ops (device_esp_led_strip_ops.h); `device_id` is the strip. A colour for each LED is the
 *  LED_COLORS block's.
 *
 *  Operation (op)  Inputs                                                       Kind
 *  COLOR           red, green, blue, white                                      CHANGE
 *  FILL            first LED, count, red, green, blue, white                    CHANGE
 *  LEVEL           level in % (float, held to 0..100), red, green, blue, white  CHANGE
 *  EFFECT          effect, speed in cycles a minute, red, green, blue, white    CHANGE
 *  BRIGHTNESS      percent (held to 0..100)                                     CHANGE
 *  OFF             -                                                            EDGE
 *
 *  Idle: `idle_op` OFF (0 = stay as it is), sent once when the block is not enabled. The other blocks of the strip that
 *  are enabled then draw again, so one block may take over from another in any order.
 */

U_PSRAM_BSS vm_pass_t g_vm_led_strip_idled[SYS_DEVICE_ID_NONE];

/** @brief The fields of a colour: red, green, blue, white (led_strip_rgbw_t). */
#define RGBW_FIELDS VM_DEV_F_U8, VM_DEV_F_U8, VM_DEV_F_U8, VM_DEV_F_U8

/** @brief The strip operations the block runs. */
static const vm_dev_op_t k_ops[] = {
    VM_DEV_OP(OWN_LED_STRIP_OP_COLOR, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 4, RGBW_FIELDS),
    VM_DEV_OP(OWN_LED_STRIP_OP_FILL, VM_DEV_ACT_CHANGE, VM_DEV_R_NONE, 6, VM_DEV_F_U16, VM_DEV_F_U16, RGBW_FIELDS),
    {.op = OWN_LED_STRIP_OP_LEVEL,
     .act = VM_DEV_ACT_CHANGE,
     .result = VM_DEV_R_NONE,
     .nfield = 5,
     .ftype = {VM_DEV_F_U16, RGBW_FIELDS},
     .scale = {10.0f},  // percent in the block, tenths on the wire
     .lim = {LED_STRIP_LEVEL_MAX}},
    {.op = OWN_LED_STRIP_OP_EFFECT,
     .act = VM_DEV_ACT_CHANGE,
     .result = VM_DEV_R_NONE,
     .nfield = 6,
     .ftype = {VM_DEV_F_U8, VM_DEV_F_I16, RGBW_FIELDS},
     .lim = {0, LED_STRIP_SPEED_MAX}},
    {.op = OWN_LED_STRIP_OP_BRIGHTNESS,
     .act = VM_DEV_ACT_CHANGE,
     .result = VM_DEV_R_NONE,
     .nfield = 1,
     .ftype = {VM_DEV_F_U8},
     .lim = {LED_STRIP_BRIGHTNESS_MAX}},
    {.op = OWN_LED_STRIP_OP_OFF, .act = VM_DEV_ACT_EDGE, .result = VM_DEV_R_NONE, .nfield = 0},
};

_Static_assert(sizeof(led_strip_fill_t) <= VM_DEV_ARGS_BYTES, "the longest value fits the engine's buffer");

VM_DEVICE_BLOCK_DEFINE(VM_BLK_LED_STRIP, 43, k_ops, 0,
                       .idled = g_vm_led_strip_idled);  // the LED strip device's own ops: colours, a bar, effects
