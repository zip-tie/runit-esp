/**
 * @file vm_screen_template.c
 * @brief The stored text templates of vm_screen_adapter: validation, the change test of their objects, and the values
 * of their slots (the text itself is vm_text's).
 */
#include "vm_screen_template.h"

#include <string.h>

#include "kconfig/vm_screen_adapter.h"
#include "vm_obj.h"
#include "vm_obj_access_core.h"
#include "utils.h"
#include "vm_screen_errors.h"
#include "vm_text.h"

_Static_assert(CONFIG_VM_SCREEN_TEMPLATES_MAX <= UINT8_MAX, "template index fits in u8");
_Static_assert(CONFIG_VM_SCREEN_TEMPLATE_TEXT_MAX <= UINT8_MAX, "template text length fits in u8");

/** @brief A stored text template: its slot descriptors and its UTF-8 text with the slot markers. */
typedef struct {
  uint8_t slot_n;                                         /**< Slots used (1 .. CONFIG_VM_SCREEN_TEMPLATE_SLOTS_MAX) */
  uint8_t text_len;                                       /**< Bytes of `text` */
  vm_screen_slot_t slots[CONFIG_VM_SCREEN_TEMPLATE_SLOTS_MAX]; /**< One per marker, in the text's order */
  uint8_t text[CONFIG_VM_SCREEN_TEMPLATE_TEXT_MAX];       /**< Literal UTF-8 bytes, markers (0xFF) included */
} template_entry_t;

/** @brief The stored templates: s_templates[0 .. s_templates_n - 1]. */
static U_PSRAM_BSS template_entry_t s_templates[CONFIG_VM_SCREEN_TEMPLATES_MAX];
/** @brief Templates in use. */
static uint32_t s_templates_n;

void vm_screen_template_clear(void) {
  s_templates_n = 0u;
}

err_h vm_screen_template_add(uint8_t widget_id, const vm_screen_slot_t *slots, uint8_t slot_n,
                             const uint8_t *text, uint32_t text_len, uint8_t *out_idx) {
  ERR_CHECK(slot_n >= 1u && slot_n <= CONFIG_VM_SCREEN_TEMPLATE_SLOTS_MAX, ERR_VM_SCREEN_TEMPLATE,
            .widget_id = widget_id);
  ERR_CHECK(text_len <= CONFIG_VM_SCREEN_TEMPLATE_TEXT_MAX, ERR_VM_SCREEN_TEMPLATE, .widget_id = widget_id);
  ERR_CHECK(vm_text_slots(text, text_len) == slot_n, ERR_VM_SCREEN_TEMPLATE, .widget_id = widget_id);
  for (uint32_t k = 0u; k < slot_n; k++) {
    ERR_CHECK(slots[k].decimals <= VM_TEXT_DECIMALS_MAX && slots[k].format < VM_TEXT_FORMAT_CNT,
              ERR_VM_SCREEN_TEMPLATE, .widget_id = widget_id);
  }
  ERR_CHECK(s_templates_n < CONFIG_VM_SCREEN_TEMPLATES_MAX, ERR_VM_SCREEN_TEMPLATES_FULL, .widget_id = widget_id,
            .max = CONFIG_VM_SCREEN_TEMPLATES_MAX);
  template_entry_t *t = &s_templates[s_templates_n];
  t->slot_n = slot_n;
  t->text_len = (uint8_t)text_len;
  memcpy(t->slots, slots, (size_t)slot_n * sizeof(vm_screen_slot_t));
  memcpy(t->text, text, text_len);
  *out_idx = (uint8_t)s_templates_n++;
  return NULL;
}

bool vm_screen_template_changed(uint8_t idx, uint32_t from) {
  const template_entry_t *t = &s_templates[idx];
  for (uint32_t k = 0u; k < t->slot_n; k++) {
    if (vm_screen_value_changed(t->slots[k].obj_id, from)) {
      return true;
    }
  }
  return false;
}

bool vm_screen_value_changed(uint16_t obj_id, uint32_t from) {
  vm_obj_h obj = vm_obj_lookup_by_id(obj_id);
  return obj != NULL && vm_obj_changed_since(obj, from);
}

void vm_screen_value_every_write(uint16_t obj_id) {
  vm_obj_h obj = vm_obj_lookup_by_id(obj_id);
  if (obj != NULL) {
    obj->head.f.every_write = 1u;
  }
}

const uint8_t *vm_screen_value(uint16_t obj_id, uint16_t idx, vm_obj_t_e *type, uint8_t *len) {
  vm_obj_h obj = vm_obj_lookup_by_id(obj_id);
  if (obj == NULL) {
    return NULL;
  }
  *type = obj->head.d.obj_t;
  if (*type == VM_OBJ_STR) {
    const uint8_t *text = vm_obj_get_payload_ptr(obj);
    const uint32_t n = (uint32_t)strnlen((const char *)text, vm_obj_get_payload_size(obj));
    *len = (uint8_t)vm_text_fit(text, n, UINT8_MAX);
    return text;
  }
  if (!vm_type_is_scalar(*type) || idx >= vm_obj_get_items_cnt(obj)) {
    return NULL;
  }
  *len = vm_obj_get_type_size(obj);
  return vm_obj_get_elem_ptr(obj, idx);
}

/** @brief vm_text_value_f of a stored template (`ctx`): the value of its slot now. */
static void slot_value(void *ctx, uint32_t slot, vm_text_value_t *out) {
  const vm_screen_slot_t *s = &((const template_entry_t *)ctx)->slots[slot];
  uint8_t len = 0u;
  out->data = vm_screen_value(s->obj_id, s->idx, &out->type, &len);
  out->len = len;
  out->decimals = s->decimals;
  out->format = s->format;
}

uint32_t vm_screen_template_render(uint8_t idx, uint8_t *out, uint32_t room) {
  template_entry_t *t = &s_templates[idx];
  return vm_text_render(t->text, t->text_len, slot_value, t, out, room);
}
