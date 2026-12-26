/**
 * @file vm_block_text.c
 * @brief The TEXT block (VM_BLK_TEXT): a text with the values of its inputs in it.
 */
#include <string.h>

#include "utils.h"
#include "vm_blocks.h"
#include "vm_text.h"

/*
 *           -------------
 *  ->EN     |   TEXT    | ->ENO
 *  ->0..n   |           | ->TEXT
 *           -------------
 *
 *  VM_BLK_TEXT -- on every enabled pass writes its template (vm_text.h: what a label of a screen has) to TEXT, with the value
 *  of input k where the template's mark k is.
 *  - An input may be a number, a true / false value or a text. `--` stands for one that is not wired or cannot be read; the
 *    latter is reported too, and drops ENO.
 *  - A text longer than TEXT is cut, between two characters.
 *  - Not enabled: TEXT keeps what it has, ENO off.
 */

/** @brief The most bytes of a template, and of the text a TEXT block writes to an output of its own. */
#define VM_BLOCK_TEXT_MAX 128

/** @brief The most bytes a TEXT block writes: into a longer variable the rest is zeros. */
#define VM_BLOCK_TEXT_WRITE_MAX 256u

#define VM_OUT_TEXT 0

/** @brief How a slot shows its number. */
typedef struct {
  uint8_t decimals;  /**< Decimal places of a float, up to VM_TEXT_DECIMALS_MAX */
  uint8_t format;    /**< vm_text_format_e */
} vm_block_text_slot_t;

_Static_assert(sizeof(vm_block_text_slot_t) == 2, "vm_block_text_slot_t must be 2 bytes");

/** @brief The state of a TEXT block: this head, `slot_n` vm_block_text_slot_t, then the `text_len` bytes of the template. */
typedef struct __attribute__((aligned(4))) {
  uint8_t slot_n;    /**< The marks in the template; slot k reads input k */
  uint8_t text_len;  /**< Bytes of the template, up to VM_BLOCK_TEXT_MAX */
  uint8_t _pad[2];   /**< Padding to 4 bytes */
} vm_block_text_data_t;

_Static_assert(sizeof(vm_block_text_data_t) == 4, "vm_block_text_data_t must be 4 bytes");

/** @brief The text of the block that runs: the blocks run one after another on the VM task. */
static U_PSRAM_BSS uint8_t s_text[VM_BLOCK_TEXT_WRITE_MAX];

static const vm_block_text_slot_t* vm_text_slot_formats(const vm_block_text_data_t* d) {
  return (const vm_block_text_slot_t*)(d + 1);
}

static const uint8_t* vm_text_template(const vm_block_text_data_t* d) {
  return (const uint8_t*)(vm_text_slot_formats(d) + d->slot_n);
}

/** @brief Load-time check: the state is as long as it says, each mark has an input and a known format, TEXT is a text. */
static bool vm_verify_text(vm_block_h b) {
  const vm_block_text_data_t* d = vm_block_get_custom_data(b);
  if (d->text_len > VM_BLOCK_TEXT_MAX || d->slot_n > b->cfg.in_cnt ||
      b->cfg.custom_len != sizeof(*d) + d->slot_n * sizeof(vm_block_text_slot_t) + d->text_len ||
      vm_text_slots(vm_text_template(d), d->text_len) != d->slot_n) {
    return false;
  }
  for (uint32_t k = 0u; k < d->slot_n; k++) {
    const vm_block_text_slot_t s = vm_text_slot_formats(d)[k];
    if (s.decimals > VM_TEXT_DECIMALS_MAX || s.format >= VM_TEXT_FORMAT_CNT) {
      return false;
    }
  }
  return vm_block_get_outputs(b)[VM_OUT_TEXT]->head.d.obj_t == VM_OBJ_STR;
}

/** @brief vm_text_value_f of the block (`ctx`): what input `slot` reads. */
static void vm_text_input(void* ctx, uint32_t slot, vm_text_value_t* out) {
  vm_block_h b = ctx;
  const vm_block_text_slot_t shown = vm_text_slot_formats(vm_block_get_custom_data(b))[slot];
  const vm_accessor_t* acc = vm_block_optional_in(b, (uint8_t)slot);
  vm_obj_payload_t p;
  if (acc == NULL || !vm_block_check(b, vm_acc_resolve(acc, &p)) || p.count == 0u) {
    return;
  }
  out->data = p.ptr;
  out->type = p.type;
  out->len = p.type == VM_OBJ_STR ? (uint32_t)strnlen((const char*)p.ptr, p.count) : 0u;
  out->decimals = shown.decimals;
  out->format = shown.format;
}

/** @brief The TEXT run function. */
static VM_HOT void vm_blk_text(vm_block_h b) {
  if (!vm_block_is_enabled(b)) {
    vm_block_set_eno(b, false);
    return;
  }
  const vm_block_text_data_t* d = vm_block_get_custom_data(b);
  vm_obj_h out = vm_block_get_outputs(b)[VM_OUT_TEXT];
  const uint32_t room = out->head.payload_size < sizeof(s_text) ? out->head.payload_size : sizeof(s_text);
  const uint32_t len = vm_text_render(vm_text_template(d), d->text_len, vm_text_input, b, s_text, room);
  BLOCK_CALL(vm_block_text_write(out, (const char*)s_text, len), b);
  vm_block_set_eno(b, !vm_block_failed(b));
}

// Text
VM_BLOCK_TYPE_DEFINE(VM_BLK_TEXT, 31, .run = vm_blk_text, .check = vm_verify_text, .max_in = 8, .min_q = 1, .max_q = 1,
                     .state_len = sizeof(vm_block_text_data_t));
