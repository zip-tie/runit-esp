/**
 * @file vm_screen_adapter.h
 * @brief vm_screen_adapter: which of the program's values set the widgets of a screen, this board's or another's. A
 *        binding ties one value (an object, an element of an array) to one single-value property of a widget (a text: a
 *        STR whole). The bindings come with the program (the app sends them after its OPEN, router/vm_screen_router.h)
 *        and go with it (the VM's reset hook). At the end of each pass the adapter asks which bound values changed
 *        (vm_screen_template.h) and sends each as sys_screen's SET command to its board's router, in LATEST (at most
 *        one on its way per binding) or EVERY (every changed pass) mode. Neither the VM nor sys_screen knows of it
 *        (vm_screen_adapter.md).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "errors.h"
#include "sys_screen.h"
#include "utils.h"
#include "vm_screen_adapter_id.h"
#include "vm_screen_errors.h"
#include "vm_screen_template.h"

/** @brief How changes of a bound value are sent to the screen. Wire format: never renumber. */
//#ref-enum @alias Screen binding mode
typedef enum vm_screen_mode_e : uint8_t {
  VM_SCREEN_MODE_LATEST = 0, //@alias Latest @description One SET on its way at most; the changes meanwhile go as one
  VM_SCREEN_MODE_EVERY  = 1, //@alias Every @description Every VM pass that wrote the value sends a SET (e.g. a chart's points)
} vm_screen_mode_e;

/** @brief The last member of vm_screen_mode_e */
#define VM_SCREEN_MODE_LAST VM_SCREEN_MODE_EVERY

/* The adapter hooks itself to the VM's passes and loads and to the boards reached before app_main
 * (vm_screen_adapter.c). */

/**
 * @brief Binds element `idx` of the program's object `obj_id` (vm_id.h; 0 for a single value) to single-value property
 * `prop` of widget `widget_id` of `board`'s screen in update mode `mode` (TEXT: a STR whole, `idx` ignored; RANGE is
 * not bindable). Whether the board is reached, the widget exists and has the property is said when a value is set.
 * @param obj_id Object of the program (vm_id.h)
 * @param idx Its element; 0 for a single value, ignored for TEXT
 * @param board CMD_SRC_SELF: this board's screen; else a board of a session (sys_session_request)
 * @param widget_id Widget of that screen (a sys_screen ID)
 * @param prop sys_screen_prop_e (single-value: 1..4 bytes or TEXT)
 * @param mode vm_screen_mode_e (LATEST or EVERY)
 * @return ERR_VM_SCREEN_PROP{widget_id, prop}, ERR_VM_SCREEN_MODE{widget_id, mode},
 *         ERR_VM_SCREEN_BIND_TAKEN{widget_id, prop}, ERR_VM_SCREEN_BINDS_FULL{widget_id, max}, or NULL
 */
MUST_USE err_h vm_screen_adapter_bind(uint16_t obj_id, uint16_t idx, uint8_t board, uint8_t widget_id,
                                      sys_screen_prop_e prop, vm_screen_mode_e mode);

/**
 * @brief Binds a text template to SYS_SCREEN_PROP_TEXT of widget `widget_id` of `board`'s screen in update mode `mode`.
 * `data` holds `slot_n` packed `vm_screen_slot_t` entries followed immediately by the UTF-8 template bytes containing
 * `slot_n` markers of VM_TEXT_SLOT_MARK (0xFF).
 * @param board CMD_SRC_SELF: this board's screen; else a board of a session (as in vm_screen_adapter_bind)
 * @param widget_id Label of that screen (a sys_screen ID)
 * @param mode vm_screen_mode_e (LATEST or EVERY)
 * @param slot_n Slot count (1 .. CONFIG_VM_SCREEN_TEMPLATE_SLOTS_MAX)
 * @param data `slot_n` vm_screen_slot_t entries, then the template's UTF-8 text
 * @param data_len Bytes at `data`
 * @return ERR_VM_SCREEN_MODE, ERR_VM_SCREEN_BIND_TAKEN, ERR_VM_SCREEN_BINDS_FULL, ERR_VM_SCREEN_TEMPLATE,
 *         ERR_VM_SCREEN_TEMPLATES_FULL, or NULL
 */
MUST_USE err_h vm_screen_adapter_bind_template(uint8_t board, uint8_t widget_id, vm_screen_mode_e mode, uint8_t slot_n,
                                               const void *data, uint32_t data_len);

/**
 * @brief Queues sys_screen's SHOW of screen `screen_id` to this board's router (the Show block), never waited
 * for: a screen the board has not is refused and reported where it runs, by the router.
 * @param screen_id Screen to show (sys_screen's ID)
 * @return router_inject's error (ERR_ROUTER_QUEUE_FULL), or NULL
 */
MUST_USE err_h vm_screen_adapter_show(uint8_t screen_id);

/**
 * @brief Queues sys_screen's SET of SYS_SCREEN_PROP_VISIBLE of widget `widget_id` to this board's router (the Show block),
 * never waited for: a widget the board has not is refused and reported where it runs, by the router.
 * @param widget_id Widget to show or hide (sys_screen's ID)
 * @param visible false hides it
 * @return router_inject's error (ERR_ROUTER_QUEUE_FULL), or NULL
 */
MUST_USE err_h vm_screen_adapter_set_visible(uint8_t widget_id, bool visible);

/** @brief Drops every binding and template (SETs still on their way are still counted until answered): the VM's reset
 * hook. */
void vm_screen_adapter_clear(void);

/** @brief Sends a SET of each binding whose value changed (LATEST: not while one is on its way): the VM's sample
 * hook */
void vm_screen_adapter_sample(void);
