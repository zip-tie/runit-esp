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
 * - Zero external dependencies (no cJSON) and zero temporary AST allocations: the parser moves a cursor over the
 *   caller's buffer, and counts the items of a folder/array before it allocates it once with vm_obj_dyn_new().
 * - vm_obj_from_json() checks the syntax and the depth (CONFIG_VM_DYN_MAX_DEPTH) of the whole text before it builds
 *   anything. What builds trusts both and checks only what is left: the length of a name or a text, and memory.
 * - A folder/array that could not be filled is released in one place, parse_items().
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
    if (count == 1u && !obj->head.f.list) {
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

  /* VM_OBJ_PTR: a list is a JSON array; else an object when children are tagged, an array when not (all-NULL -> "{}"). */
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

  if (!any_child && (!obj->head.f.list || count == 1u)) {
    return writer_puts(w, obj->head.f.list ? "[]" : "{}", 2u);
  }

  if (any_tagged && !obj->head.f.list) {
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

/* Decodes a JSON string starting at '"' into `dst`, NUL-terminated. With `dst` NULL it only validates and counts the
 * decoded UTF-8 bytes: the caller does that first, to give a `dst` with room for all of them and the NUL. */
static err_h parse_string(json_cursor_t* p, char* dst, size_t* out_len) {
  ERR_CHECK(p->cur < p->end && *p->cur == '"', ERR_BAD_ARG);
  p->cur++;
  size_t len = 0u;

  while (p->cur < p->end) {
    const unsigned char c = (unsigned char)*p->cur++;
    if (c == '"') {
      if (dst != NULL) {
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
  if (n >= 64u) {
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
      out->is_int = true;
      out->i32 = (int32_t)v;
      out->f32 = (float)v;
      return NULL;
    }
  }

  char* endptr = NULL;
  float fv = strtof(tmp, &endptr);
  if (endptr != tmp + n || !isfinite(fv)) {
    return ERR_NEW(ERR_BAD_ARG);
  }
  out->is_int = false;
  out->i32 = 0;
  out->f32 = fv;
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
} vm_json_kind_e;

/* What an object or an array holds. */
typedef struct {
  uint16_t count;
  bool     all_int;
  bool     all_num;
  bool     all_bool;
} json_items_t;

static err_h skip_value(json_cursor_t* p, uint8_t depth, vm_json_kind_e* out_kind);

/* Checks the object or the array at `p`, at nesting level `depth`, and leaves `p` past its closing bracket. */
static err_h scan_items(json_cursor_t* p, uint8_t depth, json_items_t* out) {
  const bool keyed = *p->cur++ == '{';
  const char close = keyed ? '}' : ']';
  *out = (json_items_t){.count = 0u, .all_int = true, .all_num = true, .all_bool = true};
  skip_ws(p);
  if (p->cur < p->end && *p->cur == close) {
    p->cur++;
    return NULL;
  }
  for (;;) {
    if (keyed) {
      skip_ws(p);
      ERR_TRY(parse_string(p, NULL, NULL));
      skip_ws(p);
      if (p->cur >= p->end || *p->cur != ':') return ERR_NEW(ERR_BAD_ARG);
      p->cur++;
    }
    vm_json_kind_e k = JK_NULL;
    ERR_TRY(skip_value(p, (uint8_t)(depth + 1u), &k));
    if (k != JK_INT) out->all_int = false;
    if (k != JK_INT && k != JK_FLOAT) out->all_num = false;
    if (k != JK_BOOL) out->all_bool = false;
    if (out->count == UINT16_MAX) return ERR_NEW(ERR_RANGE, .value = UINT16_MAX + 1, .min = 0, .max = UINT16_MAX);
    out->count++;

    skip_ws(p);
    if (p->cur >= p->end) return ERR_NEW(ERR_BAD_ARG);
    const char c = *p->cur++;
    if (c == close) return NULL;
    if (c != ',') return ERR_NEW(ERR_BAD_ARG);
  }
}

/* Checks the value at `p`, at nesting level `depth`, and leaves `p` past it. */
static err_h skip_value(json_cursor_t* p, uint8_t depth, vm_json_kind_e* out_kind) {
  if (depth >= CONFIG_VM_DYN_MAX_DEPTH) {
    return ERR_NEW(ERR_VM_OBJ_OWNERSHIP, .reason = VM_OWNERSHIP_DEPTH, .limit = CONFIG_VM_DYN_MAX_DEPTH);
  }
  skip_ws(p);
  if (p->cur >= p->end) {
    return ERR_NEW(ERR_BAD_ARG);
  }

  const char c = *p->cur;
  if (c == '{' || c == '[') {
    json_items_t items;
    *out_kind = c == '{' ? JK_OBJ : JK_ARR;
    return scan_items(p, depth, &items);
  }
  if (c == '"') {
    *out_kind = JK_STR;
    return parse_string(p, NULL, NULL);
  }
  if (c == '-' || isdigit((unsigned char)c)) {
    json_num_t num;
    ERR_TRY(parse_number(p, &num));
    *out_kind = num.is_int ? JK_INT : JK_FLOAT;
    return NULL;
  }
  if (match_lit(p, "true", 4u) || match_lit(p, "false", 5u)) {
    *out_kind = JK_BOOL;
    return NULL;
  }
  if (match_lit(p, "null", 4u)) {
    *out_kind = JK_NULL;
    return NULL;
  }
  return ERR_NEW(ERR_BAD_ARG);
}

/* From here on the text is known to be good JSON of a legal depth. */

static err_h parse_value(json_cursor_t* p, const char* name, uint8_t name_len, vm_obj_h* out);

static bool parse_bool(json_cursor_t* p) {
  const bool v = *p->cur == 't';
  p->cur += v ? 4 : 5;
  return v;
}

/* Skips the one character between two parts: ':', ',' or the closing bracket. */
static void skip_separator(json_cursor_t* p) {
  skip_ws(p);
  p->cur++;
}

/* Fills the pointer container `box` with `count` values; those of an object (`keyed`) are named by their keys. */
static err_h fill_items(json_cursor_t* p, bool keyed, vm_obj_h box, uint16_t count) {
  for (uint16_t idx = 0u; idx < count; idx++) {
    char key[VM_OBJ_NAME_MAX + 1u] = "";
    size_t key_len = 0u;
    if (keyed) {
      skip_ws(p);
      json_cursor_t probe = *p;
      ERR_TRY(parse_string(&probe, NULL, &key_len));
      if (key_len > VM_OBJ_NAME_MAX) {
        return ERR_NEW(ERR_VM_OBJ_NAME_TOO_LONG, .len = (uint8_t)(key_len > 255u ? 255u : key_len));
      }
      ERR_TRY(parse_string(p, key, NULL));
      skip_separator(p);
    }
    vm_obj_h child = NULL;
    ERR_TRY(parse_value(p, key, (uint8_t)key_len, &child));
    if (child != NULL) {
      err_h e = vm_obj_dyn_adopt(box, idx, child);
      if (e != NULL) {
        vm_obj_dyn_release(child);
        return e;
      }
    }
    skip_separator(p);
  }
  return NULL;
}

/* Fills the scalar array `arr` with `count` values, all of the kind its type stands for. */
static err_h fill_scalars(json_cursor_t* p, vm_obj_h arr, uint16_t count) {
  const vm_obj_t_e type = (vm_obj_t_e)arr->head.d.obj_t;
  for (uint16_t idx = 0u; idx < count; idx++) {
    skip_ws(p);
    if (type == VM_OBJ_B) {
      arr->payload[idx] = parse_bool(p);
    } else {
      json_num_t num;
      ERR_TRY(parse_number(p, &num));
      if (type == VM_OBJ_I32) {
        memcpy(arr->payload + (size_t)idx * sizeof(num.i32), &num.i32, sizeof(num.i32));
      } else {
        memcpy(arr->payload + (size_t)idx * sizeof(num.f32), &num.f32, sizeof(num.f32));
      }
    }
    skip_separator(p);
  }
  return NULL;
}

/* Builds the object or the array at `p`. */
static err_h parse_items(json_cursor_t* p, const char* name, uint8_t name_len, vm_obj_h* out) {
  const bool keyed = *p->cur == '{';
  json_cursor_t past = *p;
  json_items_t items;
  ERR_TRY(scan_items(&past, 0u, &items));

  vm_obj_t_e type = VM_OBJ_PTR;
  if (!keyed && items.count > 0u) {
    if (items.all_int) {
      type = VM_OBJ_I32;
    } else if (items.all_num) {
      type = VM_OBJ_F;
    } else if (items.all_bool) {
      type = VM_OBJ_B;
    }
  }
  /* A VM object is never empty: {} and [] get one NULL slot. */
  vm_obj_h box = NULL;
  ERR_TRY(vm_obj_dyn_new(&box, type, items.count > 0u ? items.count : 1u, name, name_len));
  box->head.f.list = !keyed;

  p->cur++;  // the opening bracket
  err_h e = type == VM_OBJ_PTR ? fill_items(p, keyed, box, items.count) : fill_scalars(p, box, items.count);
  if (e != NULL) {
    vm_obj_dyn_release(box);
    return e;
  }
  *p = past;
  *out = box;
  return NULL;
}

/* Builds the value at `p` and leaves `p` past it; null leaves `*out` NULL. */
static err_h parse_value(json_cursor_t* p, const char* name, uint8_t name_len, vm_obj_h* out) {
  skip_ws(p);
  switch (*p->cur) {
    case '{':
    case '[':
      return parse_items(p, name, name_len, out);
    case '"': {
      json_cursor_t probe = *p;
      size_t len = 0u;
      ERR_TRY(parse_string(&probe, NULL, &len));
      if (len >= UINT16_MAX) {
        return ERR_NEW(ERR_RANGE, .value = (int32_t)len, .min = 0, .max = UINT16_MAX - 1);
      }
      ERR_TRY(vm_obj_dyn_new(out, VM_OBJ_STR, (uint16_t)(len + 1u), name, name_len));
      return parse_string(p, (char*)(*out)->payload, NULL);
    }
    case 't':
    case 'f':
      ERR_TRY(vm_obj_dyn_new(out, VM_OBJ_B, 1u, name, name_len));
      (*out)->payload[0] = parse_bool(p);
      return NULL;
    case 'n':
      p->cur += 4;
      return NULL;
    default: {
      json_num_t num;
      ERR_TRY(parse_number(p, &num));
      ERR_TRY(vm_obj_dyn_new(out, num.is_int ? VM_OBJ_I32 : VM_OBJ_F, 1u, name, name_len));
      if (num.is_int) {
        memcpy((*out)->payload, &num.i32, sizeof(num.i32));
      } else {
        memcpy((*out)->payload, &num.f32, sizeof(num.f32));
      }
      return NULL;
    }
  }
}

err_h vm_obj_from_json(vm_obj_h* out, const char* json, size_t len) {
  ERR_CHECK(out != NULL && json != NULL, ERR_NULL_PTR);
  *out = NULL;

  json_cursor_t p = {.cur = json, .end = json + len};
  json_cursor_t check = p;
  vm_json_kind_e kind = JK_NULL;
  ERR_TRY(skip_value(&check, 0u, &kind));
  skip_ws(&check);
  ERR_CHECK(check.cur == check.end && kind != JK_NULL, ERR_BAD_ARG);
  return parse_value(&p, NULL, 0u, out);
}
