/**
 * @file sys_screen_router.h
 * @brief Remote interface of sys_screen: the ops under the root key MODULE_ID_SCREEN (packed, little-endian). The
 *        router registers itself (ROUTER_MODULE_REGISTER), so no component names it. It only calls the API of
 *        sys_screen.h, with no logic of its own.
 */
#pragma once

#include "router_table.h"
#include "sys_screen.h"

/**
 * @brief The table, once: X(P, OP_NAME, op code, key_t, value_t, flags) (cmd_table.h). Op codes are wire format:
 * never renumber.
 *   OP_ADD:    write makes a screen, or a widget in a screen or a widget (sys_screen_add)
 *   OP_REMOVE: write removes a screen or a widget with everything inside it (sys_screen_remove)
 *   OP_SET:    write sets a widget's property: the head, then the value's bytes (sys_screen_set)
 *   OP_SHOW:   write shows a screen (sys_screen_show)
 *   OP_SHOWN:  read answers the screen on the display, SYS_SCREEN_ID_NONE for none (sys_screen_shown)
 */
#define SCREEN_OPERATIONS(X, P)                                                                    \
    X(P, OP_ADD,    0x02, cmd_none_t, sys_screen_add_t, 0)                                         \
    X(P, OP_REMOVE, 0x03, cmd_none_t, sys_screen_id_t,  0)                                         \
    X(P, OP_SET,    0x04, cmd_none_t, sys_screen_set_t, 0)                                         \
    X(P, OP_SHOW,   0x05, cmd_none_t, sys_screen_id_t,  0)                                         \
    X(P, OP_SHOWN,  0x06, cmd_none_t, sys_screen_id_t,  0)

CMD_TABLE_DECLARE(SCREEN)

/** @brief The remote interface of the screen, under the root key MODULE_ID_SCREEN. */
ROUTER_MODULE_DECLARE(sys_screen_router);
