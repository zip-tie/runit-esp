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

#include "crc.h"
#include "utils.h"
#include "vm_blocks.h"
#include "vm_clock.h"
#include "vm_obj_dyn.h"
#include "vm_obj_json.h"

/* vm_message_send_data_t.flags */
#define SEND_F_PREV_EN   (1u << 0)  // the enable of the last pass
#define SEND_F_DUE       (1u << 1)  // the enable turned on and its message has not gone yet: it goes also when it is the one sent last

#define SEND_IN_VALUE    0
#define RECV_OUT_MESSAGE 0

/* The message of the block that runs: the blocks run one after another on the VM task, so one buffer does, in PSRAM. */
static U_PSRAM_BSS char s_buf[VM_MESSAGE_MAX + 1u];

/* ---- SEND ---- */

bool vm_message_send_verify(vm_block_h b) {
  vm_message_send_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return d.channel != 0u && d.mode <= VM_SEND_ON_CHANGE;
}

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

/**
 * @brief Resolves VALUE.
 * @param b The block; an error is reported on it.
 * @param[out] p What the value is.
 * @return Whether there is one.
 */
static bool resolve_value(vm_block_h b, vm_obj_payload_t* p) {
  BLOCK_CALL(vm_acc_resolve(vm_block_get_inputs(b)[SEND_IN_VALUE], p), b);
  return !vm_block_failed(b) && p->count != 0u && p->ptr != NULL;
}

/**
 * @brief Writes the message of a value to s_buf.
 * @param b The block; an error is reported on it.
 * @param p The value (resolve_value).
 * @return The message's bytes, 0 when there is nothing to send: an error, an empty text, a cell that points at nothing.
 */
static size_t build_message(vm_block_h b, const vm_obj_payload_t* p) {
  if (p->type != VM_OBJ_PTR && (p->type == VM_OBJ_STR || p->count == 1u)) {
    return format_scalar_or_text(p, s_buf, VM_MESSAGE_MAX);
  }

  const vm_accessor_t* acc = vm_block_get_inputs(b)[SEND_IN_VALUE];
  vm_obj_h target = p->owner;
  if (p->type == VM_OBJ_PTR && acc->count > 0u) {
    target = *(vm_obj_h*)p->ptr;
    if (target == NULL) {
      BLOCK_CALL(vm_err_null_obj(acc->id, acc->count, vm_obj_get_id(p->owner)), b);
      return 0u;
    }
  } else if (p->type == VM_OBJ_PTR && vm_obj_get_items_cnt(target) == 1u) {
    vm_obj_h child = ((vm_obj_h*)target->payload)[0];
    if (!target->head.f.tagged || (child != NULL && !child->head.f.tagged)) {
      /* 1-slot pointer cell (an unnamed output pointer or a Reference holding an untagged dynamic JSON root):
       * send the pointed object rather than wrapping it in a single-element JSON array. */
      if (child == NULL) {
        return 0u;
      }
      target = child;
    }
  }
  size_t len = 0u;
  BLOCK_CALL(vm_obj_to_json(target, s_buf, sizeof(s_buf), &len), b);
  return vm_block_failed(b) ? 0u : len;
}

/** @brief Hands the message in s_buf to the block's way. @return Whether it was taken; an error is reported on the block. */
static bool send_message(vm_block_h b, const vm_message_send_data_t* state, size_t len, vm_message_send_f send) {
  bool sent = false;
  BLOCK_CALL(send(state->channel, (const uint8_t*)s_buf, (uint32_t)len, &sent), b);
  return sent;
}

/** @brief Whether `o` or anything under it changed since `from`; a tree too deep to walk counts as changed. */
static bool tree_changed(vm_obj_h o, vm_pass_t from, uint32_t depth) {
  if (o == NULL) {
    return false;
  }
  if (vm_obj_changed_since(o, from) || depth >= CONFIG_VM_OBJ_COPY_MAX_DEPTH) {
    return true;
  }
  if (o->head.d.obj_t != VM_OBJ_PTR) {
    return false;
  }
  const uint16_t n = vm_obj_get_items_cnt(o);
  for (uint16_t i = 0; i < n; i++) {
    if (tree_changed(((vm_obj_h*)o->payload)[i], from, depth + 1u)) {
      return true;
    }
  }
  return false;
}

/** @brief Whether the message of a value may differ from the one at `from`: the value, or the wire to it, changed. */
static bool value_changed(const vm_accessor_t* acc, const vm_obj_payload_t* p, vm_pass_t from) {
  if (p->type == VM_OBJ_PTR && acc->count > 0u) {  // one slot of the owner: its other slots are not in the message
    return vm_obj_changed_since(p->owner, from) || tree_changed(*(vm_obj_h*)p->ptr, from, 0u);
  }
  return tree_changed(p->owner, from, 0u);
}

/** @brief An enabled pass of VM_SEND_ON_CHANGE. @return Whether a message went. */
static bool send_on_change(vm_block_h b, vm_message_send_data_t* state, bool rising, vm_message_send_f send) {
  const uint32_t now = (uint32_t)vm_now_ms();
  if (rising) {
    state->flags |= SEND_F_DUE;
  } else if (now - state->last_ms < state->gap_ms) {
    return false;  // a change waits: `from` stays before it
  }

  vm_obj_payload_t p;
  if (!resolve_value(b, &p)) {
    return false;
  }
  const uint32_t seen = (uint32_t)(uintptr_t)p.ptr;
  const bool due = (state->flags & SEND_F_DUE) != 0u;
  if (!due && seen == state->seen && !value_changed(vm_block_get_inputs(b)[SEND_IN_VALUE], &p, state->from)) {
    return false;
  }

  const size_t len = build_message(b, &p);
  bool sent = false;
  if (len > 0u) {
    // A write may leave the message as it was: another element of the array, a value there and back.
    const uint32_t sum = crc32_ieee((uint32_t)len, s_buf, (uint32_t)len);
    if (due || sum != state->sum) {
      state->last_ms = now;
      sent = send_message(b, state, len, send);
      if (!sent && !vm_block_failed(b)) {
        return false;  // it can't go now: the value is looked at again after the gap
      }
      state->sum = sum;  // a refused one too: a write earlier in this pass makes the next one look again
    }
  }
  state->from = g_vm_pass;
  state->seen = seen;
  if (sent || vm_block_failed(b)) {
    state->flags &= (uint8_t)~SEND_F_DUE;
  }
  return sent;
}

void vm_message_send(vm_block_h b, vm_message_send_f send) {
  vm_message_send_data_t state;
  memcpy(&state, vm_block_get_custom_data(b), sizeof(state));

  const bool en = vm_block_is_enabled(b);
  const bool rising = en && (vm_block_first_run(b) || !(state.flags & SEND_F_PREV_EN));
  state.flags = (uint8_t)(en ? (state.flags | SEND_F_PREV_EN) : (state.flags & ~SEND_F_PREV_EN));

  bool sent = false;
  if (state.mode == VM_SEND_ON_CHANGE) {
    sent = en && send_on_change(b, &state, rising, send);
  } else if (rising) {
    vm_obj_payload_t p;
    const size_t len = resolve_value(b, &p) ? build_message(b, &p) : 0u;
    sent = len > 0u && send_message(b, &state, len, send);
  }
  memcpy(vm_block_get_custom_data(b), &state, sizeof(state));
  vm_block_set_eno(b, sent);
}

/* ---- RECV ---- */

bool vm_message_recv_verify(vm_block_h b) {
  vm_message_recv_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return d.channel != 0u;
}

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
      BLOCK_CALL(vm_block_text_write(out, s_buf, len), b);
    } else if (out != NULL) {
      BLOCK_CALL(write_scalar_text(s_buf, out), b);
    }
  }
  vm_block_set_eno(b, !vm_block_failed(b));
}
