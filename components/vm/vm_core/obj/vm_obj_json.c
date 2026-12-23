#include "vm_obj_json.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kconfig/vm_core.h"
#include "vm_errors.h"
#include "vm_obj_dyn.h"

/*
 * JSON <-> VM Object conversion (vm_obj_json.h).
 *
 * Design notes:
 * - Zero external dependencies (no cJSON) and zero temporary AST allocations: the parser uses a two-pass cursor scan
 *   over the caller's buffer so each folder/array is allocated once with its exact child count via vm_obj_dyn_new()
 *   and populated with vm_obj_dyn_adopt().
 * - Every nesting level is bounded by CONFIG_VM_DYN_MAX_DEPTH to protect both task stack and dynamic tree depth.
 * - On any parse or allocation failure, partially built subtrees are freed immediately via vm_obj_dyn_release().
 */

/* ===========================================================================
 * 1. Serialization (VM object -> JSON)
 * =========================================================================== */

typedef struct {
  char*  buf;
  size_t cap;
  size_t len;
} json_writer_t;

static err_h writer_overflow(const json_writer_t* w, size_t need) {
  return ERR_NEW(ERR_RANGE, .value = (int32_t)(w->len + need), .min = 1, .max = (int32_t)(w->cap > 0u ? w->cap - 1u : 0u));
}

static err_h writer_putc(json_writer_t* w, char c) {
  if (w->len + 1u >= w->cap) {
    return writer_overflow(w, 1u);
  }
  w->buf[w->len++] = c;
  w->buf[w->len] = '\0';
  return NULL;
}

static err_h writer_puts(json_writer_t* w, const char* s, size_t n) {
  if (n >= w->cap || w->len + n >= w->cap) {
    return writer_overflow(w, n);
  }
  if (n > 0u) {
    memcpy(w->buf + w->len, s, n);
    w->len += n;
  }
  w->buf[w->len] = '\0';
  return NULL;
}

static err_h writer_cstr(json_writer_t* w, const char* s) {
  return writer_puts(w, s, strlen(s));
}

static err_h writer_json_string(json_writer_t* w, const char* s, size_t n) {
  static const char k_hex[] = "0123456789abcdef";
  ERR_TRY(writer_putc(w, '"'));
  for (size_t i = 0u; i < n; i++) {
    const unsigned char c = (unsigned char)s[i];
    switch (c) {
      case '"':  ERR_TRY(writer_puts(w, "\\\"", 2u)); break;
      case '\\': ERR_TRY(writer_puts(w, "\\\\", 2u)); break;
      case '\b': ERR_TRY(writer_puts(w, "\\b", 2u)); break;
      case '\f': ERR_TRY(writer_puts(w, "\\f", 2u)); break;
      case '\n': ERR_TRY(writer_puts(w, "\\n", 2u)); break;
      case '\r': ERR_TRY(writer_puts(w, "\\r", 2u)); break;
      case '\t': ERR_TRY(writer_puts(w, "\\t", 2u)); break;
      default:
        if (c < 0x20u) {
          char esc[6] = {'\\', 'u', '0', '0', k_hex[(c >> 4) & 0x0Fu], k_hex[c & 0x0Fu]};
          ERR_TRY(writer_puts(w, esc, sizeof(esc)));
        } else {
          ERR_TRY(writer_putc(w, (char)c));
        }
        break;
    }
  }
  return writer_putc(w, '"');
}

static err_h writer_scalar_elem(json_writer_t* w, vm_obj_t_e type, const uint8_t* ptr) {
  char tmp[32];
  int n = 0;
  switch (type) {
    case VM_OBJ_B:
      return writer_cstr(w, (*ptr != 0u) ? "true" : "false");
    case VM_OBJ_U8:
      n = snprintf(tmp, sizeof(tmp), "%u", (unsigned)*ptr);
      break;
    case VM_OBJ_U32: {
      uint32_t v = 0u;
      memcpy(&v, ptr, sizeof(v));
      n = snprintf(tmp, sizeof(tmp), "%" PRIu32, v);
      break;
    }
    case VM_OBJ_I32: {
      int32_t v = 0;
      memcpy(&v, ptr, sizeof(v));
      n = snprintf(tmp, sizeof(tmp), "%" PRId32, v);
      break;
    }
    case VM_OBJ_F: {
      float v = 0.0f;
      memcpy(&v, ptr, sizeof(v));
      if (!isfinite(v)) {
        return writer_cstr(w, "null");
      }
      if (v == 0.0f) {
        v = 0.0f;  // normalize -0.0 to 0
      }
      n = snprintf(tmp, sizeof(tmp), "%.6g", (double)v);
      break;
    }
    default:
      return ERR_NEW(ERR_VM_OBJ_BAD_TYPE, .type = (uint8_t)type);
  }
  if (n <= 0) {
    return ERR_NEW(ERR_BAD_ARG);
  }
  return writer_puts(w, tmp, (size_t)n < sizeof(tmp) ? (size_t)n : sizeof(tmp) - 1u);
}

static err_h write_obj_rec(json_writer_t* w, vm_obj_h obj, uint8_t depth) {
  if (obj == NULL) {
    return writer_cstr(w, "null");
  }
  if (depth >= CONFIG_VM_DYN_MAX_DEPTH) {
    return ERR_NEW(ERR_VM_OBJ_OWNERSHIP, .reason = VM_OWNERSHIP_DEPTH, .limit = CONFIG_VM_DYN_MAX_DEPTH);
  }

  const vm_obj_t_e type = (vm_obj_t_e)obj->head.d.obj_t;
  if (!vm_type_ok((uint8_t)type)) {
    return ERR_NEW(ERR_VM_OBJ_BAD_TYPE, .type = (uint8_t)type);
  }

  if (type == VM_OBJ_STR) {
    const char* s = (const char*)obj->payload;
    size_t len = 0u;
    while (len < obj->head.payload_size && s[len] != '\0') {
      len++;
    }
    return writer_json_string(w, s, len);
  }

  const uint16_t count = vm_obj_get_items_cnt(obj);
  if (type != VM_OBJ_PTR) {
    const uint8_t width = vm_type_width(type);
    if (count == 1u) {
      return writer_scalar_elem(w, type, obj->payload);
    }
    ERR_TRY(writer_putc(w, '['));
    for (uint16_t i = 0u; i < count; i++) {
      if (i > 0u) {
        ERR_TRY(writer_putc(w, ','));
      }
      ERR_TRY(writer_scalar_elem(w, type, obj->payload + (size_t)i * width));
    }
    return writer_putc(w, ']');
  }

  /* VM_OBJ_PTR: emit a JSON object when children are tagged, else a JSON array (all-NULL -> "{}"). */
  const vm_obj_h* kids = (const vm_obj_h*)obj->payload;
  bool any_child = false;
  bool any_tagged = false;
  for (uint16_t i = 0u; i < count; i++) {
    if (kids[i] != NULL) {
      any_child = true;
      uint8_t tag_len = 0u;
      if (vm_obj_get_tag(kids[i], &tag_len) != NULL && tag_len > 0u) {
        any_tagged = true;
      }
    }
  }

  if (!any_child) {
    return writer_puts(w, "{}", 2u);
  }

  if (any_tagged) {
    ERR_TRY(writer_putc(w, '{'));
    bool first = true;
    for (uint16_t i = 0u; i < count; i++) {
      if (kids[i] == NULL) {
        continue;
      }
      if (!first) {
        ERR_TRY(writer_putc(w, ','));
      }
      first = false;

      uint8_t tag_len = 0u;
      const char* tag = vm_obj_get_tag(kids[i], &tag_len);
      if (tag != NULL && tag_len > 0u) {
        ERR_TRY(writer_json_string(w, tag, tag_len));
      } else {
        char fallback[16];
        int fn = snprintf(fallback, sizeof(fallback), "_%u", (unsigned)i);
        ERR_TRY(writer_json_string(w, fallback, fn > 0 ? (size_t)fn : 1u));
      }
      ERR_TRY(writer_putc(w, ':'));
      ERR_TRY(write_obj_rec(w, kids[i], (uint8_t)(depth + 1u)));
    }
    return writer_putc(w, '}');
  }

  ERR_TRY(writer_putc(w, '['));
  for (uint16_t i = 0u; i < count; i++) {
    if (i > 0u) {
      ERR_TRY(writer_putc(w, ','));
    }
    ERR_TRY(write_obj_rec(w, kids[i], (uint8_t)(depth + 1u)));
  }
  return writer_putc(w, ']');
}

err_h vm_obj_to_json(vm_obj_h obj, char* out, size_t max_len, size_t* out_len) {
  ERR_CHECK(obj != NULL && out != NULL, ERR_NULL_PTR);
  ERR_CHECK(max_len >= 2u, ERR_BAD_ARG);
  json_writer_t w = {.buf = out, .cap = max_len, .len = 0u};
  w.buf[0] = '\0';
  ERR_TRY(write_obj_rec(&w, obj, 0u));
  if (out_len != NULL) {
    *out_len = w.len;
  }
  return NULL;
}

/* ===========================================================================
 * 2. Deserialization (JSON -> dynamic VM object tree)
 * =========================================================================== */

typedef struct {
  const char* cur;
  const char* end;
} json_cursor_t;

static void skip_ws(json_cursor_t* p) {
  while (p->cur < p->end) {
    const char c = *p->cur;
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      p->cur++;
    } else {
      break;
    }
  }
}

static bool match_lit(json_cursor_t* p, const char* lit, size_t n) {
  if ((size_t)(p->end - p->cur) < n || memcmp(p->cur, lit, n) != 0) {
    return false;
  }
  p->cur += n;
  return true;
}

static int hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

/* Decodes a JSON string starting at '"'. When `dst` is NULL, only validates and computes the decoded UTF-8 byte count. */
static err_h parse_string(json_cursor_t* p, char* dst, size_t dst_cap, size_t* out_len) {
  ERR_CHECK(p->cur < p->end && *p->cur == '"', ERR_BAD_ARG);
  p->cur++;
  size_t len = 0u;

  while (p->cur < p->end) {
    const unsigned char c = (unsigned char)*p->cur++;
    if (c == '"') {
      if (dst != NULL && len < dst_cap) {
        dst[len] = '\0';
      }
      if (out_len != NULL) {
        *out_len = len;
      }
      return NULL;
    }
    if (c < 0x20u) {
      return ERR_NEW(ERR_BAD_ARG);
    }
    if (c != '\\') {
      if (dst != NULL) {
        if (len >= dst_cap) return ERR_NEW(ERR_RANGE, .value = (int32_t)(len + 1u), .min = 0, .max = (int32_t)dst_cap);
        dst[len] = (char)c;
      }
      len++;
      continue;
    }

    if (p->cur >= p->end) {
      return ERR_NEW(ERR_BAD_ARG);
    }
    const char esc = *p->cur++;
    char out_c = 0;
    if (esc == 'u') {
      if ((size_t)(p->end - p->cur) < 4u) {
        return ERR_NEW(ERR_BAD_ARG);
      }
      uint32_t cp = 0u;
      for (int i = 0; i < 4; i++) {
        int hv = hex_val(p->cur[i]);
        if (hv < 0) return ERR_NEW(ERR_BAD_ARG);
        cp = (cp << 4) | (uint32_t)hv;
      }
      p->cur += 4;
      if (cp >= 0xD800u && cp <= 0xDFFFu) {
        // Past U+FFFF a character is two escapes, a high and a low surrogate; one alone is no character.
        if (cp > 0xDBFFu || (size_t)(p->end - p->cur) < 6u || p->cur[0] != '\\' || p->cur[1] != 'u') {
          return ERR_NEW(ERR_BAD_ARG);
        }
        uint32_t low = 0u;
        for (int i = 2; i < 6; i++) {
          int hv = hex_val(p->cur[i]);
          if (hv < 0) return ERR_NEW(ERR_BAD_ARG);
          low = (low << 4) | (uint32_t)hv;
        }
        if (low < 0xDC00u || low > 0xDFFFu) return ERR_NEW(ERR_BAD_ARG);
        p->cur += 6;
        cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
      }
      char utf8[4];
      size_t ulen = 0u;
      if (cp <= 0x7Fu) {
        utf8[0] = (char)cp;
        ulen = 1u;
      } else if (cp <= 0x7FFu) {
        utf8[0] = (char)(0xC0u | (cp >> 6));
        utf8[1] = (char)(0x80u | (cp & 0x3Fu));
        ulen = 2u;
      } else if (cp > 0xFFFFu) {
        utf8[0] = (char)(0xF0u | (cp >> 18));
        utf8[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        utf8[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        utf8[3] = (char)(0x80u | (cp & 0x3Fu));
        ulen = 4u;
      } else {
        utf8[0] = (char)(0xE0u | (cp >> 12));
        utf8[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        utf8[2] = (char)(0x80u | (cp & 0x3Fu));
        ulen = 3u;
      }
      if (dst != NULL) {
        if (len + ulen > dst_cap) return ERR_NEW(ERR_RANGE, .value = (int32_t)(len + ulen), .min = 0, .max = (int32_t)dst_cap);
        memcpy(dst + len, utf8, ulen);
      }
      len += ulen;
      continue;
    }

    switch (esc) {
      case '"':  out_c = '"'; break;
      case '\\': out_c = '\\'; break;
      case '/':  out_c = '/'; break;
      case 'b':  out_c = '\b'; break;
      case 'f':  out_c = '\f'; break;
      case 'n':  out_c = '\n'; break;
      case 'r':  out_c = '\r'; break;
      case 't':  out_c = '\t'; break;
      default:   return ERR_NEW(ERR_BAD_ARG);
    }
    if (dst != NULL) {
      if (len >= dst_cap) return ERR_NEW(ERR_RANGE, .value = (int32_t)(len + 1u), .min = 0, .max = (int32_t)dst_cap);
      dst[len] = out_c;
    }
    len++;
  }
  return ERR_NEW(ERR_BAD_ARG);  // unterminated string
}

typedef struct {
  bool    is_int;
  int32_t i32;
  float   f32;
} json_num_t;

static err_h parse_number(json_cursor_t* p, json_num_t* out) {
  const char* start = p->cur;
  bool is_float = false;

  if (p->cur < p->end && *p->cur == '-') {
    p->cur++;
  }
  if (p->cur >= p->end) {
    return ERR_NEW(ERR_BAD_ARG);
  }
  if (*p->cur == '0') {
    p->cur++;
  } else if (*p->cur >= '1' && *p->cur <= '9') {
    while (p->cur < p->end && isdigit((unsigned char)*p->cur)) {
      p->cur++;
    }
  } else {
    return ERR_NEW(ERR_BAD_ARG);
  }

  if (p->cur < p->end && *p->cur == '.') {
    is_float = true;
    p->cur++;
    if (p->cur >= p->end || !isdigit((unsigned char)*p->cur)) {
      return ERR_NEW(ERR_BAD_ARG);
    }
    while (p->cur < p->end && isdigit((unsigned char)*p->cur)) {
      p->cur++;
    }
  }

  if (p->cur < p->end && (*p->cur == 'e' || *p->cur == 'E')) {
    is_float = true;
    p->cur++;
    if (p->cur < p->end && (*p->cur == '+' || *p->cur == '-')) {
      p->cur++;
    }
    if (p->cur >= p->end || !isdigit((unsigned char)*p->cur)) {
      return ERR_NEW(ERR_BAD_ARG);
    }
    while (p->cur < p->end && isdigit((unsigned char)*p->cur)) {
      p->cur++;
    }
  }

  const size_t n = (size_t)(p->cur - start);
  if (n == 0u || n >= 64u) {
    return ERR_NEW(ERR_BAD_ARG);
  }
  char tmp[64];
  memcpy(tmp, start, n);
  tmp[n] = '\0';

  if (!is_float) {
    errno = 0;
    char* endptr = NULL;
    long long v = strtoll(tmp, &endptr, 10);
    if (errno == 0 && endptr == tmp + n && v >= INT32_MIN && v <= INT32_MAX) {
      if (out != NULL) {
        out->is_int = true;
        out->i32 = (int32_t)v;
        out->f32 = (float)v;
      }
      return NULL;
    }
  }

  char* endptr = NULL;
  float fv = strtof(tmp, &endptr);
  if (endptr != tmp + n || !isfinite(fv)) {
    return ERR_NEW(ERR_BAD_ARG);
  }
  if (out != NULL) {
    out->is_int = false;
    out->i32 = 0;
    out->f32 = fv;
  }
  return NULL;
}

typedef enum {
  JK_OBJ = 0,
  JK_ARR,
  JK_STR,
  JK_INT,
  JK_FLOAT,
  JK_BOOL,
  JK_NULL,
} json_kind_t;

static err_h skip_value(json_cursor_t* p, uint8_t depth, json_kind_t* out_kind) {
  if (depth >= CONFIG_VM_DYN_MAX_DEPTH) {
    return ERR_NEW(ERR_VM_OBJ_OWNERSHIP, .reason = VM_OWNERSHIP_DEPTH, .limit = CONFIG_VM_DYN_MAX_DEPTH);
  }
  skip_ws(p);
  if (p->cur >= p->end) {
    return ERR_NEW(ERR_BAD_ARG);
  }

  const char c = *p->cur;
  if (c == '{') {
    p->cur++;
    skip_ws(p);
    if (p->cur < p->end && *p->cur == '}') {
      p->cur++;
      if (out_kind) *out_kind = JK_OBJ;
      return NULL;
    }
    for (;;) {
      skip_ws(p);
      ERR_TRY(parse_string(p, NULL, 0u, NULL));
      skip_ws(p);
      if (p->cur >= p->end || *p->cur != ':') return ERR_NEW(ERR_BAD_ARG);
      p->cur++;
      ERR_TRY(skip_value(p, (uint8_t)(depth + 1u), NULL));
      skip_ws(p);
      if (p->cur >= p->end) return ERR_NEW(ERR_BAD_ARG);
      if (*p->cur == ',') {
        p->cur++;
        continue;
      }
      if (*p->cur == '}') {
        p->cur++;
        if (out_kind) *out_kind = JK_OBJ;
        return NULL;
      }
      return ERR_NEW(ERR_BAD_ARG);
    }
  }

  if (c == '[') {
    p->cur++;
    skip_ws(p);
    if (p->cur < p->end && *p->cur == ']') {
      p->cur++;
      if (out_kind) *out_kind = JK_ARR;
      return NULL;
    }
    for (;;) {
      ERR_TRY(skip_value(p, (uint8_t)(depth + 1u), NULL));
      skip_ws(p);
      if (p->cur >= p->end) return ERR_NEW(ERR_BAD_ARG);
      if (*p->cur == ',') {
        p->cur++;
        continue;
      }
      if (*p->cur == ']') {
        p->cur++;
        if (out_kind) *out_kind = JK_ARR;
        return NULL;
      }
      return ERR_NEW(ERR_BAD_ARG);
    }
  }

  if (c == '"') {
    ERR_TRY(parse_string(p, NULL, 0u, NULL));
    if (out_kind) *out_kind = JK_STR;
    return NULL;
  }

  if (c == 't') {
    if (!match_lit(p, "true", 4u)) return ERR_NEW(ERR_BAD_ARG);
    if (out_kind) *out_kind = JK_BOOL;
    return NULL;
  }
  if (c == 'f') {
    if (!match_lit(p, "false", 5u)) return ERR_NEW(ERR_BAD_ARG);
    if (out_kind) *out_kind = JK_BOOL;
    return NULL;
  }
  if (c == 'n') {
    if (!match_lit(p, "null", 4u)) return ERR_NEW(ERR_BAD_ARG);
    if (out_kind) *out_kind = JK_NULL;
    return NULL;
  }
  if (c == '-' || isdigit((unsigned char)c)) {
    json_num_t num;
    ERR_TRY(parse_number(p, &num));
    if (out_kind) *out_kind = num.is_int ? JK_INT : JK_FLOAT;
    return NULL;
  }
  return ERR_NEW(ERR_BAD_ARG);
}

static err_h parse_value(json_cursor_t* p, const char* name, uint8_t name_len, uint8_t depth, vm_obj_h* out);

static err_h parse_object(json_cursor_t* p, const char* name, uint8_t name_len, uint8_t depth, vm_obj_h* out) {
  /* Pass 1: count members so we allocate the folder with its exact slot count. */
  json_cursor_t scan = *p;
  scan.cur++;  // skip '{'
  skip_ws(&scan);
  uint16_t count = 0u;
  if (scan.cur < scan.end && *scan.cur == '}') {
    scan.cur++;
  } else {
    for (;;) {
      skip_ws(&scan);
      ERR_TRY(parse_string(&scan, NULL, 0u, NULL));
      skip_ws(&scan);
      if (scan.cur >= scan.end || *scan.cur != ':') return ERR_NEW(ERR_BAD_ARG);
      scan.cur++;
      ERR_TRY(skip_value(&scan, (uint8_t)(depth + 1u), NULL));
      if (count == UINT16_MAX) return ERR_NEW(ERR_RANGE, .value = count, .min = 0, .max = UINT16_MAX);
      count++;
      skip_ws(&scan);
      if (scan.cur >= scan.end) return ERR_NEW(ERR_BAD_ARG);
      if (*scan.cur == ',') {
        scan.cur++;
        continue;
      }
      if (*scan.cur == '}') {
        scan.cur++;
        break;
      }
      return ERR_NEW(ERR_BAD_ARG);
    }
  }

  /* Allocate folder (VM objects require payload_size > 0, so {} gets 1 NULL slot). */
  vm_obj_h folder = NULL;
  ERR_TRY(vm_obj_dyn_new(&folder, VM_OBJ_PTR, count > 0u ? count : 1u, name, name_len));

  /* Pass 2: parse and adopt each member. */
  p->cur++;  // skip '{'
  skip_ws(p);
  if (count == 0u) {
    p->cur++;  // skip '}'
    *out = folder;
    return NULL;
  }

  for (uint16_t idx = 0u; idx < count; idx++) {
    skip_ws(p);
    json_cursor_t key_probe = *p;
    size_t key_len = 0u;
    err_h e = parse_string(&key_probe, NULL, 0u, &key_len);
    if (e != NULL) {
      vm_obj_dyn_release(folder);
      return e;
    }
    if (key_len > VM_OBJ_NAME_MAX) {
      vm_obj_dyn_release(folder);
      return ERR_NEW(ERR_VM_OBJ_NAME_TOO_LONG, .len = (uint8_t)(key_len > 255u ? 255u : key_len));
    }
    char key[VM_OBJ_NAME_MAX + 1u];
    e = parse_string(p, key, sizeof(key), &key_len);
    if (e != NULL) {
      vm_obj_dyn_release(folder);
      return e;
    }

    skip_ws(p);
    if (p->cur >= p->end || *p->cur != ':') {
      vm_obj_dyn_release(folder);
      return ERR_NEW(ERR_BAD_ARG);
    }
    p->cur++;

    vm_obj_h child = NULL;
    e = parse_value(p, key, (uint8_t)key_len, (uint8_t)(depth + 1u), &child);
    if (e != NULL) {
      vm_obj_dyn_release(folder);
      return e;
    }
    if (child != NULL) {
      e = vm_obj_dyn_adopt(folder, idx, child);
      if (e != NULL) {
        vm_obj_dyn_release(child);
        vm_obj_dyn_release(folder);
        return e;
      }
    }

    skip_ws(p);
    if (idx + 1u < count) {
      if (p->cur >= p->end || *p->cur != ',') {
        vm_obj_dyn_release(folder);
        return ERR_NEW(ERR_BAD_ARG);
      }
      p->cur++;
    } else {
      if (p->cur >= p->end || *p->cur != '}') {
        vm_obj_dyn_release(folder);
        return ERR_NEW(ERR_BAD_ARG);
      }
      p->cur++;
    }
  }

  *out = folder;
  return NULL;
}

static err_h parse_array(json_cursor_t* p, const char* name, uint8_t name_len, uint8_t depth, vm_obj_h* out) {
  /* Pass 1: count elements and detect homogeneous scalar arrays (int / float / bool). */
  json_cursor_t scan = *p;
  scan.cur++;  // skip '['
  skip_ws(&scan);
  uint16_t count = 0u;
  bool all_int = true;
  bool all_num = true;
  bool all_bool = true;

  if (scan.cur < scan.end && *scan.cur == ']') {
    scan.cur++;
  } else {
    for (;;) {
      json_kind_t k = JK_NULL;
      ERR_TRY(skip_value(&scan, (uint8_t)(depth + 1u), &k));
      if (k != JK_INT) all_int = false;
      if (k != JK_INT && k != JK_FLOAT) all_num = false;
      if (k != JK_BOOL) all_bool = false;
      if (count == UINT16_MAX) return ERR_NEW(ERR_RANGE, .value = count, .min = 0, .max = UINT16_MAX);
      count++;
      skip_ws(&scan);
      if (scan.cur >= scan.end) return ERR_NEW(ERR_BAD_ARG);
      if (*scan.cur == ',') {
        scan.cur++;
        continue;
      }
      if (*scan.cur == ']') {
        scan.cur++;
        break;
      }
      return ERR_NEW(ERR_BAD_ARG);
    }
  }

  p->cur++;  // skip '['
  skip_ws(p);
  if (count == 0u) {
    vm_obj_h empty = NULL;
    ERR_TRY(vm_obj_dyn_new(&empty, VM_OBJ_PTR, 1u, name, name_len));
    p->cur++;  // skip ']'
    *out = empty;
    return NULL;
  }

  /* Compact homogeneous scalar arrays. */
  if (all_int || all_num || all_bool) {
    const vm_obj_t_e etype = all_int ? VM_OBJ_I32 : (all_num ? VM_OBJ_F : VM_OBJ_B);
    vm_obj_h arr = NULL;
    ERR_TRY(vm_obj_dyn_new(&arr, etype, count, name, name_len));
    for (uint16_t idx = 0u; idx < count; idx++) {
      skip_ws(p);
      if (all_bool) {
        uint8_t bv = 0u;
        if (match_lit(p, "true", 4u)) {
          bv = 1u;
        } else if (match_lit(p, "false", 5u)) {
          bv = 0u;
        } else {
          vm_obj_dyn_release(arr);
          return ERR_NEW(ERR_BAD_ARG);
        }
        arr->payload[idx] = bv;
      } else {
        json_num_t num;
        err_h e = parse_number(p, &num);
        if (e != NULL) {
          vm_obj_dyn_release(arr);
          return e;
        }
        if (all_int) {
          memcpy(arr->payload + (size_t)idx * sizeof(int32_t), &num.i32, sizeof(int32_t));
        } else {
          memcpy(arr->payload + (size_t)idx * sizeof(float), &num.f32, sizeof(float));
        }
      }
      skip_ws(p);
      if (idx + 1u < count) {
        if (p->cur >= p->end || *p->cur != ',') {
          vm_obj_dyn_release(arr);
          return ERR_NEW(ERR_BAD_ARG);
        }
        p->cur++;
      } else {
        if (p->cur >= p->end || *p->cur != ']') {
          vm_obj_dyn_release(arr);
          return ERR_NEW(ERR_BAD_ARG);
        }
        p->cur++;
      }
    }
    *out = arr;
    return NULL;
  }

  /* Heterogeneous / object / string / nested array -> VM_OBJ_PTR array of untagged children. */
  vm_obj_h arr = NULL;
  ERR_TRY(vm_obj_dyn_new(&arr, VM_OBJ_PTR, count, name, name_len));
  for (uint16_t idx = 0u; idx < count; idx++) {
    vm_obj_h child = NULL;
    err_h e = parse_value(p, NULL, 0u, (uint8_t)(depth + 1u), &child);
    if (e != NULL) {
      vm_obj_dyn_release(arr);
      return e;
    }
    if (child != NULL) {
      e = vm_obj_dyn_adopt(arr, idx, child);
      if (e != NULL) {
        vm_obj_dyn_release(child);
        vm_obj_dyn_release(arr);
        return e;
      }
    }
    skip_ws(p);
    if (idx + 1u < count) {
      if (p->cur >= p->end || *p->cur != ',') {
        vm_obj_dyn_release(arr);
        return ERR_NEW(ERR_BAD_ARG);
      }
      p->cur++;
    } else {
      if (p->cur >= p->end || *p->cur != ']') {
        vm_obj_dyn_release(arr);
        return ERR_NEW(ERR_BAD_ARG);
      }
      p->cur++;
    }
  }
  *out = arr;
  return NULL;
}

static err_h parse_value(json_cursor_t* p, const char* name, uint8_t name_len, uint8_t depth, vm_obj_h* out) {
  *out = NULL;
  if (depth >= CONFIG_VM_DYN_MAX_DEPTH) {
    return ERR_NEW(ERR_VM_OBJ_OWNERSHIP, .reason = VM_OWNERSHIP_DEPTH, .limit = CONFIG_VM_DYN_MAX_DEPTH);
  }
  skip_ws(p);
  if (p->cur >= p->end) {
    return ERR_NEW(ERR_BAD_ARG);
  }

  const char c = *p->cur;
  if (c == '{') {
    return parse_object(p, name, name_len, depth, out);
  }
  if (c == '[') {
    return parse_array(p, name, name_len, depth, out);
  }
  if (c == '"') {
    json_cursor_t probe = *p;
    size_t slen = 0u;
    ERR_TRY(parse_string(&probe, NULL, 0u, &slen));
    if (slen >= UINT16_MAX) {
      return ERR_NEW(ERR_RANGE, .value = (int32_t)slen, .min = 0, .max = UINT16_MAX - 1);
    }
    vm_obj_h s = NULL;
    ERR_TRY(vm_obj_dyn_new(&s, VM_OBJ_STR, (uint16_t)(slen + 1u), name, name_len));
    err_h e = parse_string(p, (char*)s->payload, slen + 1u, &slen);
    if (e != NULL) {
      vm_obj_dyn_release(s);
      return e;
    }
    *out = s;
    return NULL;
  }
  if (c == 't' || c == 'f') {
    uint8_t bv = 0u;
    if (c == 't') {
      if (!match_lit(p, "true", 4u)) return ERR_NEW(ERR_BAD_ARG);
      bv = 1u;
    } else {
      if (!match_lit(p, "false", 5u)) return ERR_NEW(ERR_BAD_ARG);
      bv = 0u;
    }
    vm_obj_h b = NULL;
    ERR_TRY(vm_obj_dyn_new(&b, VM_OBJ_B, 1u, name, name_len));
    b->payload[0] = bv;
    *out = b;
    return NULL;
  }
  if (c == 'n') {
    if (!match_lit(p, "null", 4u)) return ERR_NEW(ERR_BAD_ARG);
    *out = NULL;
    return NULL;
  }
  if (c == '-' || isdigit((unsigned char)c)) {
    json_num_t num;
    ERR_TRY(parse_number(p, &num));
    vm_obj_h o = NULL;
    if (num.is_int) {
      ERR_TRY(vm_obj_dyn_new(&o, VM_OBJ_I32, 1u, name, name_len));
      memcpy(o->payload, &num.i32, sizeof(num.i32));
    } else {
      ERR_TRY(vm_obj_dyn_new(&o, VM_OBJ_F, 1u, name, name_len));
      memcpy(o->payload, &num.f32, sizeof(num.f32));
    }
    *out = o;
    return NULL;
  }
  return ERR_NEW(ERR_BAD_ARG);
}

err_h vm_obj_from_json(vm_obj_h* out, const char* json, size_t len) {
  ERR_CHECK(out != NULL && json != NULL, ERR_NULL_PTR);
  *out = NULL;

  json_cursor_t p = {.cur = json, .end = json + len};
  vm_obj_h root = NULL;
  ERR_TRY(parse_value(&p, NULL, 0u, 0u, &root));
  skip_ws(&p);
  if (p.cur != p.end || root == NULL) {
    vm_obj_dyn_release(root);
    return ERR_NEW(ERR_BAD_ARG);
  }
  *out = root;
  return NULL;
}
