/**
 * @file sys_screen_props.h
 * @brief sys_screen's tables (sys_screen_props.c): the properties of each widget type and what each property
 *        takes. Private to sys_screen; sys_screen_prop_size (sys_screen.h) is how others read a property's
 *        value size.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "sys_screen.h"
#include "sys_screen_interface.h"

/** @brief What a property takes: its value's size, its reset, its most, its pool */
typedef struct {
    uint8_t size;             /**< Value bytes: 0 for a text (up to CONFIG_SYS_SCREEN_TEXT_MAX), 1/2/4/8 for numbers */
    bool real;                /**< The number is an f32 */
    bool reset;               /**< 0 bytes resets it back to the engine's default (or inherited) */
    uint8_t pool;             /**< The pool's bytes the engine takes per unit of the number (a chart's points) */
    uint32_t max;             /**< The largest value of a number (its len bytes, unsigned); 0: any (the engine clamps) */
} sys_screen_prop_def_t;

/** @brief The properties of each type, a bit per sys_screen_prop_e, by sys_screen_type_e */
extern const uint32_t sys_screen_type_props[SYS_SCREEN_TYPE_LAST + 1];

/** @brief What each property takes, by sys_screen_prop_e */
extern const sys_screen_prop_def_t sys_screen_props[SYS_SCREEN_PROP_LAST + 1];
