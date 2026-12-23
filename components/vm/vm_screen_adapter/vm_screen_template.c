/**
 * @file vm_screen_template.c
 * @brief The stored text templates of vm_screen_adapter: validation, the change test of their objects, and rendering
 * of the text with its slots' values.
 */
#include "vm_screen_template.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "kconfig/vm_screen_adapter.h"
#include "vm_obj.h"
#include "vm_obj_access_core.h"
#include "utils.h"
#include "vm_screen_errors.h"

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
  uint32_t marks = 0u;
  for (uint32_t i = 0u; i < text_len; i++) {
    if (text[i] == VM_SCREEN_TEMPLATE_SLOT_MARK) {
      marks++;
    }
  }
  ERR_CHECK(marks == slot_n, ERR_VM_SCREEN_TEMPLATE, .widget_id = widget_id);
  for (uint32_t k = 0u; k < slot_n; k++) {
    ERR_CHECK(slots[k].decimals <= VM_SCREEN_TEMPLATE_DECIMALS_MAX && slots[k].format < VM_SCREEN_SLOT_FORMAT_CNT,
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

const uint8_t *vm_screen_value(uint16_t obj_id, uint16_t idx, uint8_t *type, uint8_t *len) {
  vm_obj_h obj = vm_obj_lookup_by_id(obj_id);
  if (obj == NULL) {
    return NULL;
  }
  *type = obj->head.d.obj_t;
  if (*type == VM_OBJ_STR) {
    const uint8_t *text = vm_obj_get_payload_ptr(obj);
    const uint32_t n = (uint32_t)strnlen((const char *)text, vm_obj_get_payload_size(obj));
    *len = (uint8_t)vm_screen_utf8_fit(text, n, UINT8_MAX);
    return text;
  }
  if (!vm_type_is_scalar(*type) || idx >= vm_obj_get_items_cnt(obj)) {
    return NULL;
  }
  *len = vm_obj_get_type_size(obj);
  return vm_obj_get_elem_ptr(obj, idx);
}

uint32_t vm_screen_utf8_fit(const uint8_t *p, uint32_t len, uint32_t room) {
  uint32_t n = len < room ? len : room;
  if (n < len) {
    while (n > 0u && (p[n] & 0xC0u) == 0x80u) {
      n--;  // p[n] continues a character: cut before it
    }
  }
  return n;
}

bool vm_screen_number(uint8_t type, const uint8_t *p, double *out) {
  switch (type) {
    case VM_OBJ_U8:
    case VM_OBJ_B:   *out = p[0]; return true;
    case VM_OBJ_U32: { uint32_t v; memcpy(&v, p, 4u); *out = v; return true; }
    case VM_OBJ_I32: { int32_t v; memcpy(&v, p, 4u); *out = v; return true; }
    case VM_OBJ_F:   { float v; memcpy(&v, p, 4u); *out = v; return isfinite(v); }
    default:         return false;
  }
}

/**
 * @brief Appends what fits of `len` bytes at `src` to `out[*pos..room)`, cut only between UTF-8 characters.
 * @param[out] out Output buffer.
 * @param[in,out] pos Write position in `out`; advanced by the bytes written.
 * @param room Size of `out`.
 * @param src Bytes to append.
 * @param len Their count.
 * @return true when all of them fit; false when not all did (the text ends there).
 */
static bool append(uint8_t *out, uint32_t *pos, uint32_t room, const void *src, uint32_t len) {
  const uint32_t n = vm_screen_utf8_fit(src, len, room - *pos);
  memcpy(&out[*pos], src, n);
  *pos += n;
  return n == len;
}

/**
 * @brief Formats `s` seconds as a time of day (HH:MM:SS, the day dropped) or a duration (H:MM:SS, the hours unbounded,
 * a minus sign below 0).
 * @param[out] buf Output buffer.
 * @param cap Size of `buf`.
 * @param s Seconds.
 * @param format VM_SCREEN_SLOT_TIME or VM_SCREEN_SLOT_DURATION.
 * @return The length the text takes, as snprintf returns it (without the NUL).
 */
static int format_time(char *buf, size_t cap, double s, uint8_t format) {
  if (format == VM_SCREEN_SLOT_TIME) {
    const int64_t day = ((int64_t)floor(s) % 86400 + 86400) % 86400;
    return snprintf(buf, cap, "%02d:%02d:%02d", (int)(day / 3600), (int)(day / 60 % 60), (int)(day % 60));
  }
  const int64_t t = (int64_t)floor(fabs(s));
  return snprintf(buf, cap, "%s%lld:%02d:%02d", s < 0.0 ? "-" : "", (long long)(t / 3600), (int)(t / 60 % 60),
                  (int)(t % 60));
}

/**
 * @brief Appends slot `slot`'s value: a text whole, a number by its format, `--` when there is none to show.
 * @param[out] out Output buffer.
 * @param[in,out] pos Write position in `out`; advanced by the bytes written.
 * @param room Size of `out`.
 * @param slot The slot descriptor.
 * @return true when all of the value fit (as append()).
 */
static bool append_slot(uint8_t *out, uint32_t *pos, uint32_t room, const vm_screen_slot_t *slot) {
  uint8_t type;
  uint8_t len;
  const uint8_t *data = vm_screen_value(slot->obj_id, slot->idx, &type, &len);
  if (data != NULL && type == VM_OBJ_STR) {
    return append(out, pos, room, data, len);
  }
  char buf[48];  // the longest: a float's 39 digits, a sign, a point and 6 decimals
  int n = 0;
  double x;
  if (data != NULL && vm_screen_number(type, data, &x)) {
    if (slot->format == VM_SCREEN_SLOT_NUMBER) {
      n = snprintf(buf, sizeof(buf), "%.*f", type == VM_OBJ_F ? (int)slot->decimals : 0, x);
    } else if (fabs(x) <= 1e15) {
      n = format_time(buf, sizeof(buf), x, slot->format);
    }
  }
  if (n <= 0) {
    return append(out, pos, room, "--", 2u);
  }
  return append(out, pos, room, buf, (uint32_t)n);
}

uint32_t vm_screen_template_render(uint8_t idx, uint8_t *out, uint32_t room) {
  const template_entry_t *t = &s_templates[idx];
  uint32_t pos = 0u;
  uint32_t start = 0u;  // the literal span since the last mark
  uint32_t slot = 0u;
  for (uint32_t i = 0u; i <= t->text_len; i++) {
    const bool end = i == t->text_len;
    if (!end && t->text[i] != VM_SCREEN_TEMPLATE_SLOT_MARK) {
      continue;
    }
    if (!append(out, &pos, room, &t->text[start], i - start) ||
        (!end && !append_slot(out, &pos, room, &t->slots[slot++]))) {
      break;
    }
    start = i + 1u;
  }
  return pos;
}
