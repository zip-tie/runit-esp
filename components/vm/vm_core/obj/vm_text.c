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

bool vm_text_number(vm_obj_t_e type, const uint8_t* p, double* out) {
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

#define DAY_S 86400
/** @brief The seconds since 1970 of 1 January of the year 1, and of the year 10000. */
#define DATE_FROM_S (-62135596800.0)
#define DATE_TO_S   253402300800.0

/**
 * @brief Writes the day `days` after 1 January 1970 as DD.MM.YYYY (the years 1 to 9999).
 * @return As snprintf.
 */
static int format_date(char* buf, size_t cap, int32_t days) {
  // Counted from 1 March of the year 0, so a leap day is the last of its year; an era is 400 years, the same days each.
  const uint32_t from_march = (uint32_t)(days + 719468);
  const uint32_t era = from_march / 146097u, day = from_march % 146097u;
  const uint32_t year = (day - day / 1460u + day / 36524u - day / 146096u) / 365u;
  const uint32_t of_year = day - (365u * year + year / 4u - year / 100u);
  const uint32_t month = (5u * of_year + 2u) / 153u;  // 0: March
  return snprintf(buf, cap, "%02u.%02u.%04u", (unsigned)(of_year - (153u * month + 2u) / 5u + 1u),
                  (unsigned)(month < 10u ? month + 3u : month - 9u), (unsigned)(era * 400u + year + (month < 10u ? 0u : 1u)));
}

/**
 * @brief Formats `s` seconds as a time, a date or a duration.
 * @param[out] buf Output buffer.
 * @param cap Size of `buf`.
 * @param s Seconds, at most 1e15 either way.
 * @param format vm_text_format_e, not VM_TEXT_NUMBER.
 * @return The length the text takes, as snprintf returns it (without the NUL); 0: there is no such date.
 */
static int format_time(char* buf, size_t cap, double s, vm_text_format_e format) {
  if (format != VM_TEXT_DURATION) {
    const int64_t t = (int64_t)floor(s);
    const int day = (int)((t % DAY_S + DAY_S) % DAY_S);
    int n = 0;
    if (format == VM_TEXT_DATE || format == VM_TEXT_DATE_TIME) {
      if (s < DATE_FROM_S || s >= DATE_TO_S) {
        return 0;
      }
      n = format_date(buf, cap, (int32_t)((t - day) / DAY_S));
    }
    switch (format) {
      case VM_TEXT_DATE:      return n;
      case VM_TEXT_DATE_TIME: return n + snprintf(&buf[n], cap - (size_t)n, " %02d:%02d", day / 3600, day / 60 % 60);
      case VM_TEXT_TIME_SHORT: return snprintf(buf, cap, "%02d:%02d", day / 3600, day / 60 % 60);
      default:                return snprintf(buf, cap, "%02d:%02d:%02d", day / 3600, day / 60 % 60, day % 60);
    }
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
