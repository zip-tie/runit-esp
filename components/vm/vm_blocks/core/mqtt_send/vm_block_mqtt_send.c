#include "vm_blocks.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "cmd.h"
#include "sys_mqtt_link.h"
#include "utils.h"
#include "vm_obj_json.h"

/*
 *           -------------
 *  ->EN     |           | ->ENO
 *  ->VALUE  | MQTT_SEND |
 *           -------------
 *
 *  VM_BLK_MQTT_SEND -- Publishes VALUE on an MQTT channel (provider ID created in Connections) via sys_mqtt_link_send.
 *
 *  - Fires once per rising edge of its enable: a pulse from EDGE, PERIODIC or ON_EVENT publishes one message;
 *    a block with no enable sources publishes once when the program starts.
 *  - VALUE may be:
 *      * a folder / pointer object (VM_OBJ_PTR) or scalar array -> serialized as compact JSON via vm_obj_to_json(),
 *      * a text variable (VM_OBJ_STR) -> raw UTF-8 bytes up to the first NUL,
 *      * a single scalar (float / i32 / u32 / u8 / bool) -> compact ASCII text.
 *  - Queues through sys_mqtt_link_send with CMD_SEND_NOWAIT (never blocks the VM task). When the broker is offline
 *    (ERR_MQTT_NOT_CONNECTED) or the queue is full (ERR_BUSY), ENO stays false without faulting the program.
 */

#define VM_MQTT_SEND_F_PREV_EN (1u << 0)

typedef struct __attribute__((aligned(4))) {
  uint8_t channel;  // Provider ID of the MQTT channel, never 0.
  uint8_t flags;
  uint8_t _pad[2];
} vm_block_mqtt_send_data_t;

_Static_assert(sizeof(vm_block_mqtt_send_data_t) == 4, "vm_block_mqtt_send_data_t must be 4 bytes");

typedef enum vm_in_mqtt_send_e {
  VM_IN_MQTT_SEND_VALUE = 0,
} vm_in_mqtt_send_e;

/* VM passes execute sequentially on the supervisor task; keeping the TX scratch in PSRAM saves stack and internal DRAM. */
static U_PSRAM_BSS char s_mqtt_send_buf[SYS_MQTT_MAX_MSG_SIZE + 1u];

static bool vm_verify_mqtt_send(vm_block_h b) {
  vm_block_mqtt_send_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  return d.channel != 0u;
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

/* Enable-driven, on the rising edge of the enable level. */
static void vm_blk_mqtt_send(vm_block_h b) {
  vm_block_mqtt_send_data_t state;
  memcpy(&state, vm_block_get_custom_data(b), sizeof(state));

  const bool en = vm_block_is_enabled(b);
  const bool rising = en && (vm_block_first_run(b) || !(state.flags & VM_MQTT_SEND_F_PREV_EN));
  state.flags = (uint8_t)(en ? (state.flags | VM_MQTT_SEND_F_PREV_EN) : (state.flags & ~VM_MQTT_SEND_F_PREV_EN));
  memcpy(vm_block_get_custom_data(b), &state, sizeof(state));

  if (!rising) {
    vm_block_set_eno(b, false);
    return;
  }

  const vm_accessor_t* val_acc = vm_block_get_inputs(b)[VM_IN_MQTT_SEND_VALUE];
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
         * publish the pointed object rather than wrapping it in a single-element JSON array. */
        if (child == NULL) {
          vm_block_set_eno(b, false);
          return;
        }
        target = child;
      }
    }
    BLOCK_CALL(vm_obj_to_json(target, s_mqtt_send_buf, sizeof(s_mqtt_send_buf), &len), b);
    if (vm_block_failed(b)) {
      vm_block_set_eno(b, false);
      return;
    }
  } else if (p.type != VM_OBJ_STR && p.count > 1u) {
    BLOCK_CALL(vm_obj_to_json(p.owner, s_mqtt_send_buf, sizeof(s_mqtt_send_buf), &len), b);
    if (vm_block_failed(b)) {
      vm_block_set_eno(b, false);
      return;
    }
  } else {
    len = format_scalar_or_text(&p, s_mqtt_send_buf, SYS_MQTT_MAX_MSG_SIZE);
  }

  if (len == 0u) {
    vm_block_set_eno(b, false);
    return;
  }

  err_h err = sys_mqtt_link_send(state.channel, (const uint8_t*)s_mqtt_send_buf, (uint32_t)len, CMD_SEND_NOWAIT, 0u);
  if (err != NULL) {
    const uint32_t tag = err_root_tag(err);
    if (tag == ERR_MQTT_NOT_CONNECTED || tag == ERR_BUSY) {
      err_free(err);
      vm_block_set_eno(b, false);
      return;
    }
    BLOCK_CALL(err, b);
    vm_block_set_eno(b, false);
    return;
  }
  vm_block_set_eno(b, true);
}

// MQTT send
VM_BLOCK_TYPE_DEFINE(VM_BLK_MQTT_SEND, 23, .run = vm_blk_mqtt_send, .check = vm_verify_mqtt_send, .max_in = 1,
                     .required_in = 0x1u, .state_len = sizeof(vm_block_mqtt_send_data_t));
