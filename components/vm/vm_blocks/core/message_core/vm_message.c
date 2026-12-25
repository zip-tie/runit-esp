/**
 * @file vm_message.c
 * @brief The pass of the blocks that send and receive messages (vm_message.h).
 */
#include "vm_message.h"

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "utils.h"
#include "vm_blocks.h"
#include "vm_obj_dyn.h"
#include "vm_obj_json.h"

#define SEND_F_PREV_EN   (1u << 0)  // vm_message_send_data_t.flags
#define SEND_IN_VALUE    0
#define RECV_OUT_MESSAGE 0

/* The message of the block that runs: the blocks run one after another on the VM task, so one buffer does, in PSRAM. */
static U_PSRAM_BSS char s_buf[VM_MESSAGE_MAX + 1u];

bool vm_message_verify(vm_block_h b) {
  return *(const uint8_t*)vm_block_get_custom_data(b) != 0u;  // `channel` is the first byte of both states
}

_Static_assert(offsetof(vm_message_send_data_t, channel) == 0 && offsetof(vm_message_recv_data_t, channel) == 0,
               "vm_message_verify");

/* ---- SEND ---- */

static size_t format_scalar_or_text(const vm_obj_payload_t* p, char* out, size_t max_len) {
  if (p->type == VM_OBJ_STR) {
    const char* s = (const char*)p->ptr;
    const size_t limit = p->count < max_len ? (size_t)p->count : max_len;
    size_t len = 0u;
    while (len < limit && s[len] != '\0') {
      len++;
    }
    if (len > 0u) {
      memcpy(out, s, len);
    }
    return len;
  }

  int n = 0;
  switch ((vm_obj_t_e)p->type) {
    case VM_OBJ_F: {
      float v = 0.0f;
      memcpy(&v, p->ptr, sizeof(v));
      n = snprintf(out, max_len, "%.6g", (double)v);
      break;
    }
    case VM_OBJ_I32: {
      int32_t v = 0;
      memcpy(&v, p->ptr, sizeof(v));
      n = snprintf(out, max_len, "%" PRId32, v);
      break;
    }
    case VM_OBJ_U32: {
      uint32_t v = 0;
      memcpy(&v, p->ptr, sizeof(v));
      n = snprintf(out, max_len, "%" PRIu32, v);
      break;
    }
    case VM_OBJ_U8: {
      uint8_t v = *(const uint8_t*)p->ptr;
      n = snprintf(out, max_len, "%u", (unsigned)v);
      break;
    }
    case VM_OBJ_B: {
      uint8_t v = *(const uint8_t*)p->ptr;
      n = snprintf(out, max_len, "%u", v != 0u ? 1u : 0u);
      break;
    }
    default:
      return 0u;
  }
  if (n <= 0) {
    return 0u;
  }
  return (size_t)n < max_len ? (size_t)n : max_len - 1u;
}

/* Enable-driven, on the rising edge of the enable level. */
void vm_message_send(vm_block_h b, vm_message_send_f send) {
  vm_message_send_data_t state;
  memcpy(&state, vm_block_get_custom_data(b), sizeof(state));

  const bool en = vm_block_is_enabled(b);
  const bool rising = en && (vm_block_first_run(b) || !(state.flags & SEND_F_PREV_EN));
  state.flags = (uint8_t)(en ? (state.flags | SEND_F_PREV_EN) : (state.flags & ~SEND_F_PREV_EN));
  memcpy(vm_block_get_custom_data(b), &state, sizeof(state));

  if (!rising) {
    vm_block_set_eno(b, false);
    return;
  }

  const vm_accessor_t* val_acc = vm_block_get_inputs(b)[SEND_IN_VALUE];
  vm_obj_payload_t p;
  BLOCK_CALL(vm_acc_resolve(val_acc, &p), b);
  if (vm_block_failed(b) || p.count == 0u || p.ptr == NULL) {
    vm_block_set_eno(b, false);
    return;
  }

  size_t len = 0u;
  if (p.type == VM_OBJ_PTR) {
    vm_obj_h target = p.owner;
    if (val_acc->count > 0u) {
      target = *(vm_obj_h*)p.ptr;
      if (target == NULL) {
        BLOCK_CALL(vm_err_null_obj(val_acc->id, val_acc->count, vm_obj_get_id(p.owner)), b);
        vm_block_set_eno(b, false);
        return;
      }
    } else if (vm_obj_get_items_cnt(target) == 1u) {
      vm_obj_h child = ((vm_obj_h*)target->payload)[0];
      if (!target->head.f.tagged || (child != NULL && !child->head.f.tagged)) {
        /* 1-slot pointer cell (an unnamed output pointer or a Reference holding an untagged dynamic JSON root):
         * send the pointed object rather than wrapping it in a single-element JSON array. */
        if (child == NULL) {
          vm_block_set_eno(b, false);
          return;
        }
        target = child;
      }
    }
    BLOCK_CALL(vm_obj_to_json(target, s_buf, sizeof(s_buf), &len), b);
    if (vm_block_failed(b)) {
      vm_block_set_eno(b, false);
      return;
    }
  } else if (p.type != VM_OBJ_STR && p.count > 1u) {
    BLOCK_CALL(vm_obj_to_json(p.owner, s_buf, sizeof(s_buf), &len), b);
    if (vm_block_failed(b)) {
      vm_block_set_eno(b, false);
      return;
    }
  } else {
    len = format_scalar_or_text(&p, s_buf, VM_MESSAGE_MAX);
  }

  if (len == 0u) {
    vm_block_set_eno(b, false);
    return;
  }

  bool sent = false;
  BLOCK_CALL(send(state.channel, (const uint8_t*)s_buf, (uint32_t)len, &sent), b);
  vm_block_set_eno(b, sent);
}

/* ---- RECV ---- */

static bool eq_ci(const char* a, const char* b) {
  while (*a != '\0' && *b != '\0') {
    if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
      return false;
    }
    a++;
    b++;
  }
  return *a == '\0' && *b == '\0';
}

/**
 * @brief Writes the number or keyword of a message to a number or boolean variable. A whole number goes in exactly (a float
 * has 24 bits only), any other one as a float.
 * @param text The message, NUL-terminated; spaces around the value are allowed, anything else is not.
 * @param out  The variable.
 * @return NULL, ERR_BAD_ARG for a text that is no number or keyword, or the error of the write.
 */
static err_h write_scalar_text(char* text, vm_obj_h out) {
  while (isspace((unsigned char)*text)) {
    text++;
  }
  size_t len = strlen(text);
  while (len > 0u && isspace((unsigned char)text[len - 1u])) {
    len--;
  }
  text[len] = '\0';
  ERR_CHECK(len > 0u, ERR_BAD_ARG);

  if (eq_ci(text, "true") || eq_ci(text, "on")) {
    const bool on = true;
    return VM_OBJ_SET_SCALAR(on, out);
  }
  if (eq_ci(text, "false") || eq_ci(text, "off")) {
    const bool off = false;
    return VM_OBJ_SET_SCALAR(off, out);
  }

  char* end = NULL;
  const long long whole = strtoll(text, &end, 10);
  if (end == text + len && whole >= INT32_MIN && whole <= INT32_MAX) {
    const int32_t v = (int32_t)whole;
    return VM_OBJ_SET_SCALAR(v, out);
  }
  if (end == text + len && whole > INT32_MAX && whole <= UINT32_MAX) {
    const uint32_t v = (uint32_t)whole;
    return VM_OBJ_SET_SCALAR(v, out);
  }
  const float val = strtof(text, &end);
  ERR_CHECK(end == text + len && isfinite(val), ERR_BAD_ARG);
  return VM_OBJ_SET_SCALAR(val, out);
}

static err_h write_text_object(vm_obj_h out, const uint8_t* data, size_t len) {
  if (out == NULL) {
    return vm_obj_null_obj_err();
  }
  if (!out->head.f.mutable) {
    return vm_obj_not_mutable_err(vm_obj_get_id(out));
  }
  const size_t cap = out->head.payload_size;
  const size_t copy = len < cap ? len : cap;
  bool differs = (memcmp(out->payload, data, copy) != 0);
  if (!differs) {
    for (size_t i = copy; i < cap; i++) {
      if (out->payload[i] != 0u) {
        differs = true;
        break;
      }
    }
  }
  if (vm_obj_write_counts(out, differs)) {
    if (copy > 0u) {
      memcpy(out->payload, data, copy);
    }
    if (copy < cap) {
      memset(out->payload + copy, 0, cap - copy);
    }
    vm_obj_touch(out);
  }
  return NULL;
}

/* Enable-driven: pulses ENO for one pass whenever a newer message arrived on the channel. */
void vm_message_recv(vm_block_h b, vm_message_poll_f poll) {
  if (!vm_block_is_enabled(b)) {
    vm_block_set_eno(b, false);
    return;
  }

  vm_message_recv_data_t state;
  memcpy(&state, vm_block_get_custom_data(b), sizeof(state));

  size_t len = 0u;
  if (!poll(state.channel, &state.last_seq, (uint8_t*)s_buf, VM_MESSAGE_MAX, &len)) {
    vm_block_set_eno(b, false);
    return;
  }
  memcpy(vm_block_get_custom_data(b), &state, sizeof(state));
  s_buf[len] = '\0';

  if (b->cfg.q_cnt > RECV_OUT_MESSAGE) {
    vm_obj_h out = vm_block_get_outputs(b)[RECV_OUT_MESSAGE];
    if (out != NULL && out->head.d.obj_t == VM_OBJ_PTR) {
      vm_obj_h parsed = NULL;
      err_h e = vm_obj_from_json(&parsed, s_buf, len);
      if (e == NULL) {
        e = vm_obj_link_direct(out, 0u, parsed);
        if (e != NULL) {
          vm_obj_dyn_release(parsed);
        }
      }
      BLOCK_CALL(e, b);
    } else if (out != NULL && out->head.d.obj_t == VM_OBJ_STR) {
      BLOCK_CALL(write_text_object(out, (const uint8_t*)s_buf, len), b);
    } else if (out != NULL) {
      BLOCK_CALL(write_scalar_text(s_buf, out), b);
    }
  }
  vm_block_set_eno(b, !vm_block_failed(b));
}
