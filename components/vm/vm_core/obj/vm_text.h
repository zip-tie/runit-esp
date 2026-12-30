/**
 * @file vm_text.h
 * @brief Text templates of the VM: a text with values in it. The app compiles what the user wrote to UTF-8 with one mark
 * (VM_TEXT_SLOT_MARK) where each value goes, so no `{}` is parsed on the board. Used by the labels of a screen
 * (vm_screen_template) and by the TEXT block.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "vm_obj.h"

enum {
  /** @brief The byte of a template that stands for the next value (never a byte of UTF-8). */
  VM_TEXT_SLOT_MARK = 0xFFu,
  /** @brief The most decimal places of a number. */
  VM_TEXT_DECIMALS_MAX = 6u,
};

/** @brief How a slot shows a number. Wire format: never renumber. */
typedef enum vm_text_format_e : uint8_t {
  VM_TEXT_NUMBER     = 0, /**< Decimal: `decimals` places for a float */
  VM_TEXT_TIME       = 1, /**< A time of day, HH:MM:SS, from seconds (since midnight or 1970: the day is dropped) */
  VM_TEXT_DURATION   = 2, /**< A length of time, H:MM:SS, from seconds; the hours do not wrap, a minus sign below 0 */
  VM_TEXT_TIME_SHORT = 3, /**< TIME without its seconds, HH:MM */
  VM_TEXT_DATE       = 4, /**< The day, DD.MM.YYYY, of seconds since 1970; `--` outside the years 1 to 9999 */
  VM_TEXT_DATE_TIME  = 5, /**< DATE and TIME_SHORT, DD.MM.YYYY HH:MM */
  VM_TEXT_FORMAT_CNT,
} vm_text_format_e;

/** @brief The value of a slot, and how it is shown. */
typedef struct {
  const uint8_t* data;      /**< A number's bytes, or a text's; NULL: there is none, `--` stands for it */
  uint32_t len;             /**< Bytes of a text, up to the zeros that fill its buffer; ignored for a number */
  vm_obj_t_e type;          /**< A number (U8, U32, I32, F, B) or STR; `--` for any other */
  uint8_t decimals;         /**< Decimal places of a float shown as a NUMBER */
  vm_text_format_e format;  /**< Ignored for a text */
} vm_text_value_t;

/** @brief Gives the value of slot `slot` (0 is the first mark of the template). */
typedef void (*vm_text_value_f)(void* ctx, uint32_t slot, vm_text_value_t* out);

/**
 * @brief How many slots a template has.
 * @param text The template's bytes.
 * @param len  Their count.
 * @return The marks in it.
 */
uint32_t vm_text_slots(const uint8_t* text, uint32_t len);

/**
 * @brief Writes a template with its values filled in: up to `room` bytes, cut only between UTF-8 characters.
 * @param text The template's bytes.
 * @param len  Their count.
 * @param value Gives each slot's value, asked once per slot in their order.
 * @param ctx  Handed to `value`.
 * @param[out] out Receives the text, without a NUL.
 * @param room Bytes available at `out`.
 * @return The bytes written.
 */
uint32_t vm_text_render(const uint8_t* text, uint32_t len, vm_text_value_f value, void* ctx, uint8_t* out, uint32_t room);

/**
 * @brief How many of `len` UTF-8 bytes at `p` fit in `room`, cut only between characters.
 * @param p Text bytes.
 * @param len Their count.
 * @param room Bytes available.
 * @return The count that fits.
 */
uint32_t vm_text_fit(const uint8_t* p, uint32_t len, uint32_t room);

/**
 * @brief The number at `p` of VM type `type` (U8, B, U32, I32, F) as a double.
 * @param type vm_obj_t_e of the value.
 * @param p Address of the value's bytes.
 * @param[out] out Receives the number.
 * @return false for any other type (STR) or a float that is not finite.
 */
bool vm_text_number(vm_obj_t_e type, const uint8_t* p, double* out);
