/**
 * @file vm_screen_router.h
 * @brief Remote interface of vm_screen_adapter: the ops under the root key MODULE_ID_VM_SCREEN (packed,
 *        little-endian). The app sends them after the program's OPEN, as part of the program; the next OPEN or
 *        RESET drops them. The router registers itself (ROUTER_MODULE_REGISTER), so no component names it. It only
 *        calls the API of vm_screen_adapter.h, with no logic of its own.
 */
#pragma once

#include "router_table.h"
#include "vm_screen_adapter.h"

/** @brief OP_BIND args: a value bound directly to a widget's property */
typedef struct {
  uint16_t obj_id;         /**< The program's object (vm_id.h) */
  uint16_t idx;            /**< Its element, 0 for a single value; a text is whole, this ignored */
  uint8_t board;           /**< The screen's board: CMD_SRC_SELF this one, else a board of a session */
  uint8_t widget_id;       /**< The widget: a sys_screen ID of that board */
  sys_screen_prop_e prop;  /**< A property of one value */
  vm_screen_mode_e mode;
} __attribute__((packed)) vm_screen_wire_bind_t;

/** @brief OP_BIND_TEMPLATE head; followed by `slot_n` vm_screen_slot_t entries and UTF-8 text with 0xFF markers */
typedef struct {
  uint8_t board;     /**< The screen's board: CMD_SRC_SELF this one, else a board of a session */
  uint8_t widget_id; /**< The widget: a sys_screen label ID of that board */
  vm_screen_mode_e mode;
  uint8_t slot_n;    /**< Slot count (1 .. CONFIG_VM_SCREEN_TEMPLATE_SLOTS_MAX) */
} __attribute__((packed)) vm_screen_wire_template_t;

/**
 * @brief The table, once: X(P, OP_NAME, op code, key_t, value_t, flags) (cmd_table.h). Op codes are wire format:
 * never renumber.
 *   OP_BIND:          write binds a value to a widget's property (vm_screen_adapter_bind)
 *   OP_BIND_TEMPLATE: write binds a text template to a label's TEXT (vm_screen_adapter_bind_template)
 */
#define VM_SCREEN_OPERATIONS(X, P)                                           \
  X(P, OP_BIND,          0x01, cmd_none_t, vm_screen_wire_bind_t,     0)     \
  X(P, OP_BIND_TEMPLATE, 0x02, cmd_none_t, vm_screen_wire_template_t, 0)

CMD_TABLE_DECLARE(VM_SCREEN)

/** @brief The remote interface of the screen's bindings, under the root key MODULE_ID_VM_SCREEN. */
ROUTER_MODULE_DECLARE(vm_screen_router);
