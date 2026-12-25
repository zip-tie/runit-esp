/**
 * @file vm_text.c
 * @brief Text templates of the VM (vm_text.h): the text with its slots' values.
 */
#include "vm_text.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "vm_obj.h"

uint32_t vm_text_slots(const uint8_t* text, uint32_t len) {
  uint32_t marks = 0u;
  for (uint32_t i = 0u; i < len; i++) {
    if (text[i] == VM_TEXT_SLOT_MARK) {
      marks++;
    }
  }
  return marks;
}

uint32_t vm_text_fit(const uint8_t* p, uint32_t len, uint32_t room) {
  uint32_t n = len < room ? len : room;
  if (n < len) {
    while (n > 0u && (p[n] & 0xC0u) == 0x80u) {
      n--;  // p[n] continues a character: cut before it
    }
  }
  return n;
}

bool vm_text_number(uint8_t type, const uint8_t* p, double* out) {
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
static bool append(uint8_t* out, uint32_t* pos, uint32_t room, const void* src, uint32_t len) {
  const uint32_t n = vm_text_fit(src, len, room - *pos);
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
 * @param format VM_TEXT_TIME or VM_TEXT_DURATION.
 * @return The length the text takes, as snprintf returns it (without the NUL).
 */
static int format_time(char* buf, size_t cap, double s, uint8_t format) {
  if (format == VM_TEXT_TIME) {
    const int64_t day = ((int64_t)floor(s) % 86400 + 86400) % 86400;
    return snprintf(buf, cap, "%02d:%02d:%02d", (int)(day / 3600), (int)(day / 60 % 60), (int)(day % 60));
  }
  const int64_t t = (int64_t)floor(fabs(s));
  return snprintf(buf, cap, "%s%lld:%02d:%02d", s < 0.0 ? "-" : "", (long long)(t / 3600), (int)(t / 60 % 60),
                  (int)(t % 60));
}

/** @brief Appends a slot's value: a text whole, a number by its format, `--` for none. @return Whether all of it fit. */
static bool append_value(uint8_t* out, uint32_t* pos, uint32_t room, const vm_text_value_t* v) {
  if (v->data != NULL && v->type == VM_OBJ_STR) {
    return append(out, pos, room, v->data, v->len);
  }
  char buf[48];  // the longest: a float's 39 digits, a sign, a point and 6 decimals
  int n = 0;
  double x;
  if (v->data != NULL && vm_text_number(v->type, v->data, &x)) {
    if (v->format == VM_TEXT_NUMBER) {
      n = snprintf(buf, sizeof(buf), "%.*f", v->type == VM_OBJ_F ? (int)v->decimals : 0, x);
    } else if (fabs(x) <= 1e15) {
      n = format_time(buf, sizeof(buf), x, v->format);
    }
  }
  if (n <= 0) {
    return append(out, pos, room, "--", 2u);
  }
  return append(out, pos, room, buf, (uint32_t)n);
}

uint32_t vm_text_render(const uint8_t* text, uint32_t len, vm_text_value_f value, void* ctx, uint8_t* out, uint32_t room) {
  uint32_t pos = 0u;
  uint32_t start = 0u;  // the literal span since the last mark
  uint32_t slot = 0u;
  bool fits = true;
  for (uint32_t i = 0u; i <= len; i++) {
    const bool end = i == len;
    if (!end && text[i] != VM_TEXT_SLOT_MARK) {
      continue;
    }
    fits = fits && append(out, &pos, room, &text[start], i - start);
    if (!end) {
      vm_text_value_t v = {0};
      value(ctx, slot++, &v);
      fits = fits && append_value(out, &pos, room, &v);
    }
    start = i + 1u;
  }
  return pos;
}
