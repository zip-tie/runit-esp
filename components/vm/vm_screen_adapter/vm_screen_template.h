/**
 * @file vm_screen_template.h
 * @brief Text templates for vm_screen_adapter: a format string containing VM_SCREEN_TEMPLATE_SLOT_MARK (0xFF) markers
 *        paired with an array of VM value slots (obj_id, idx, float decimals, format). No `{}` parsing runs on the board: the
 *        app compiles user text into literal UTF-8 spans separated by 0xFF slot bytes. Rendered output is plain UTF-8
 *        sent as the SYS_SCREEN_PROP_TEXT SET command of sys_screen.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "errors.h"
#include "utils.h"

enum {
  /** @brief Byte inside template text marking where the next slot is inserted (invalid UTF-8, never collides). */
  VM_SCREEN_TEMPLATE_SLOT_MARK = 0xFFu,
  /** @brief Maximum decimal places accepted for float formatting. */
  VM_SCREEN_TEMPLATE_DECIMALS_MAX = 6u,
};

/** @brief How a slot shows a number. */
typedef enum {
  VM_SCREEN_SLOT_NUMBER   = 0, /**< Decimal: `decimals` places for a float */
  VM_SCREEN_SLOT_TIME     = 1, /**< A time of day, HH:MM:SS, from seconds (since midnight or 1970: the day is dropped) */
  VM_SCREEN_SLOT_DURATION = 2, /**< A length of time, H:MM:SS, from seconds; the hours do not wrap, a minus sign below 0 */
  VM_SCREEN_SLOT_FORMAT_CNT,
} vm_screen_slot_format_e;

/** @brief One value slot of a text template (packed wire format, 6 bytes). */
typedef struct {
  uint16_t obj_id;  /**< The VM object (vm_id.h) */
  uint16_t idx;     /**< Its element, 0 for a single value; ignored for STR */
  uint8_t decimals; /**< Float decimal places (0..6) of a NUMBER; ignored for integers, bools, STR and times */
  uint8_t format;   /**< vm_screen_slot_format_e; ignored for STR */
} __attribute__((packed)) vm_screen_slot_t;

_Static_assert(sizeof(vm_screen_slot_t) == 6, "vm_screen_slot_t is 6 bytes on the wire");

/** @brief Drops all stored templates (called from vm_screen_adapter_clear). */
void vm_screen_template_clear(void);

/**
 * @brief Validates and stores a text template, returning its index in `*out_idx`.
 * @param widget_id Widget ID (for error context)
 * @param slots     Array of `slot_n` slot descriptors
 * @param slot_n    Slot count (1 .. CONFIG_VM_SCREEN_TEMPLATE_SLOTS_MAX); must equal the count of 0xFF bytes in `text`
 * @param text      UTF-8 literal bytes with `slot_n` markers of VM_SCREEN_TEMPLATE_SLOT_MARK (0xFF)
 * @param text_len  Byte length of `text` (at most CONFIG_VM_SCREEN_TEMPLATE_TEXT_MAX)
 * @param[out] out_idx Stored template index
 * @return ERR_VM_SCREEN_TEMPLATE, ERR_VM_SCREEN_TEMPLATES_FULL, or NULL
 */
MUST_USE err_h vm_screen_template_add(uint8_t widget_id, const vm_screen_slot_t *slots, uint8_t slot_n,
                                      const uint8_t *text, uint32_t text_len, uint8_t *out_idx);

/**
 * @brief Whether any slot's object of template `idx` (one vm_screen_template_add gave) changed since `from`.
 * @param idx Template index.
 * @param from VM window (vm_obj.h).
 * @return true when one of them changed.
 */
bool vm_screen_template_changed(uint8_t idx, uint32_t from);

/**
 * @brief Renders template `idx` (one vm_screen_template_add gave) into `out`: up to `room` bytes, cut only between
 * UTF-8 characters.
 * @param idx Template index.
 * @param[out] out Receives the rendered text.
 * @param room Bytes available at `out`.
 * @return Number of bytes written to `out`
 */
uint32_t vm_screen_template_render(uint8_t idx, uint8_t *out, uint32_t room);

/**
 * @brief Whether object `obj_id` (vm_id.h) changed since the VM's window `from` (vm_obj.h). It has no side effect: a
 * template tests each of its slots against the same `from`. An object that is not there never changed.
 * @param obj_id Object ID.
 * @param from VM window.
 * @return true when it changed.
 */
bool vm_screen_value_changed(uint16_t obj_id, uint32_t from);

/**
 * @brief Every write of object `obj_id` is a change from now on, the same value again too (`every_write`, vm_obj.h): an
 * `EVERY` binding's source, a chart's point at every write. For the program's life: its objects are made anew. An
 * object that is not there is left.
 * @param obj_id Object ID.
 */
void vm_screen_value_every_write(uint16_t obj_id);

/**
 * @brief One value of object `obj_id`: its element `idx` (0 for a single value), or a text (STR) up to the zeros that
 * fill its buffer, `idx` ignored.
 * Only from the VM's sample hook: the bytes are the program's, valid until the hook returns.
 * @param obj_id Object ID.
 * @param idx Element (see above).
 * @param[out] type vm_obj_t_e: a number (U8, U32, I32, F, B) or STR
 * @param[out] len  The bytes: one element, or a text's (whole characters, up to UINT8_MAX)
 * @return The bytes (packed, little-endian), or NULL when there is no such value: no object of that ID, an element
 *         past the end, a type that holds none
 */
const uint8_t *vm_screen_value(uint16_t obj_id, uint16_t idx, uint8_t *type, uint8_t *len);

/**
 * @brief The number at `p` of VM type `type` (U8, B, U32, I32, F) as a double, for the adapter and the slots.
 * @param type vm_obj_t_e of the value.
 * @param p Address of the value's bytes.
 * @param[out] out Receives the number.
 * @return false for any other type (STR) or a float that is not finite
 */
bool vm_screen_number(uint8_t type, const uint8_t *p, double *out);

/**
 * @brief How many of `len` UTF-8 bytes at `p` fit in `room`, cut only between characters.
 * @param p Text bytes.
 * @param len Their count.
 * @param room Bytes available.
 * @return The count that fits.
 */
uint32_t vm_screen_utf8_fit(const uint8_t *p, uint32_t len, uint32_t room);
