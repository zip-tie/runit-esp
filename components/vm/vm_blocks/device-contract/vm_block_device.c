/**
 * @file vm_block_device.c
 * @brief The engine of the device blocks: the body that runs a device operation, and the load-time check of a block.
 */
#include "vm_exec.h"
#include "vm_block_device.h"

#include <math.h>
#include <string.h>

#include "sys_watch_errors.h"
#include "vm_blocks.h"

/** @brief The size of the answer buffer: the largest answer, a mirror read's key and two i32. */
#define OUT_BYTES 12u

/**
 * @brief Finds the row of an operation on one side: the READ rows are the read side, the others the write side.
 * @param[in] c   The contract's table
 * @param[in] op  The operation ID
 * @param[in] dir The side: CMD_DIR_READ or CMD_DIR_WRITE
 * @return The row, or NULL when the contract has no such operation on that side
 */
static const vm_dev_op_t* op_find(const vm_dev_contract_t* c, uint16_t op, uint8_t dir) {
  for (uint8_t i = 0; i < c->count; i++) {
    if (c->ops[i].op == op && (c->ops[i].act == VM_DEV_ACT_READ) == (dir == CMD_DIR_READ)) {
      return &c->ops[i];
    }
  }
  return NULL;
}

/**
 * @brief Counts the outputs a read operation fills: none for VM_DEV_R_NONE, two or four for the multi-value results,
 * else one.
 * @param[in] op The table row
 * @return The number of outputs
 */
static uint8_t result_count(const vm_dev_op_t* op) {
  switch (op->result) {
    case VM_DEV_R_NONE:
      return 0;
    case VM_DEV_R_I32X2:
    case VM_DEV_R_U8X2:
      return 2;
    case VM_DEV_R_U8X4:
      return 4;
    default:
      return 1;
  }
}

/**
 * @brief Whether a read operation answers bytes (one per output) rather than i32 values.
 * @param[in] op The table row
 * @return true for VM_DEV_R_U8, VM_DEV_R_U8X2 and VM_DEV_R_U8X4
 */
static bool result_is_u8(const vm_dev_op_t* op) {
  return op->result == VM_DEV_R_U8 || op->result == VM_DEV_R_U8X2 || op->result == VM_DEV_R_U8X4;
}

/**
 * @brief The wire size of an argument field.
 * @param[in] t The field type, vm_dev_ftype_e
 * @return 1 for a u8 or bool field, 2 for an i16 or u16 field, else 4 (u32, i32)
 */
static uint8_t ftype_size(uint8_t t) {
  switch (t) {
    case VM_DEV_F_U8:
    case VM_DEV_F_B:
      return 1;
    case VM_DEV_F_I16:
    case VM_DEV_F_U16:
      return 2;
    default:
      return 4;
  }
}

/**
 * @brief A scaled field's value in wire units: the block's float times the scale, rounded and saturated to the
 * field's range.
 * @param[in] op The table row
 * @param[in] i  The field index
 * @param[in] f  The block's value, a float in the block's unit
 * @return The wire value; 0 for a value that is not finite
 */
static int32_t scaled(const vm_dev_op_t* op, uint8_t i, float f) {
  if (!isfinite(f)) {
    return 0;
  }
  float lo = -2147483520.0f, hi = 2147483520.0f;
  switch (op->ftype[i]) {
    case VM_DEV_F_U8:
      lo = 0, hi = UINT8_MAX;
      break;
    case VM_DEV_F_B:
      lo = 0, hi = 1;
      break;
    case VM_DEV_F_I16:
      lo = INT16_MIN, hi = INT16_MAX;
      break;
    case VM_DEV_F_U16:
      lo = 0, hi = UINT16_MAX;
      break;
    case VM_DEV_F_U32:
      lo = 0;  // a u32 field stays within i32 here: no scaled field of the tables is that large
      break;
    default:
      break;
  }
  const float x = roundf(f * op->scale[i]);
  return (int32_t)(x < lo ? lo : x > hi ? hi : x);
}

/**
 * @brief Saturates a value to its field's limit: -lim..lim, or 0..lim for an unsigned field.
 * @param[in] op The table row
 * @param[in] i  The field index
 * @param[in] v  The value to saturate
 * @return The value, saturated; unchanged when the field has no limit
 */
static int32_t limited(const vm_dev_op_t* op, uint8_t i, int32_t v) {
  const int32_t lim = op->lim[i];
  if (lim <= 0) {
    return v;
  }
  const bool is_signed = op->ftype[i] == VM_DEV_F_I16 || op->ftype[i] == VM_DEV_F_I32;
  const int32_t lo = is_signed ? -lim : 0;
  return v < lo ? lo : v > lim ? lim : v;
}

/**
 * @brief A constant of the state as the field's value, not yet limited: a bool field is 0 or 1; a scaled field's
 * constant holds the bits of a float, converted to wire units.
 * @param[in] op  The table row
 * @param[in] i   The field index
 * @param[in] raw The constant as stored in the state
 * @return The field's value
 */
static int32_t const_value(const vm_dev_op_t* op, uint8_t i, int32_t raw) {
  if (op->scale[i] <= 0.0f) {
    return op->ftype[i] == VM_DEV_F_B ? (raw != 0) : raw;
  }
  float f;
  memcpy(&f, &raw, sizeof(f));
  return scaled(op, i, f);
}

/**
 * @brief Reads field `i` as the device will see it: its input when wired, else its constant.
 * @param[in]  b     The block
 * @param[in]  op    The table row
 * @param[in]  d     The block's state (the constants)
 * @param[in]  i     The field index
 * @param[out] out   The field as an i32 (a u32 kept as its bits), not yet limited
 * @param[out] shown For a scaled field, its value in the block's unit; not written for an unscaled field
 * @return The error of reading the input, else NULL
 */
static err_h field_read(vm_block_h b, const vm_dev_op_t* op, const vm_block_device_data_t* d, uint8_t i, int32_t* out,
                        float* shown) {
  const vm_accessor_t* in = vm_block_optional_in(b, i);
  if (in == NULL) {
    if (op->scale[i] > 0.0f) {
      memcpy(shown, &d->k[i], sizeof(*shown));
    }
    *out = const_value(op, i, d->k[i]);
    return NULL;
  }
  if (op->scale[i] > 0.0f) {
    float f = 0;
    ERR_TRY(VM_OBJ_SCALAR_GET(f, in));
    *shown = f;
    *out = scaled(op, i, f);
    return NULL;
  }
  switch (op->ftype[i]) {
    case VM_DEV_F_U8: {
      uint8_t v = 0;
      ERR_TRY(VM_OBJ_SCALAR_GET(v, in));
      *out = v;
      return NULL;
    }
    case VM_DEV_F_B: {
      uint8_t v = 0;
      ERR_TRY(VM_OBJ_SCALAR_GET(v, in));
      *out = v != 0;
      return NULL;
    }
    case VM_DEV_F_U32: {
      uint32_t v = 0;
      ERR_TRY(VM_OBJ_SCALAR_GET(v, in));
      *out = (int32_t)v;
      return NULL;
    }
    case VM_DEV_F_I16: {
      int32_t v = 0;
      ERR_TRY(VM_OBJ_SCALAR_GET(v, in));
      *out = v > INT16_MAX ? INT16_MAX : v < INT16_MIN ? INT16_MIN : v;
      return NULL;
    }
    case VM_DEV_F_U16: {
      uint32_t v = 0;
      ERR_TRY(VM_OBJ_SCALAR_GET(v, in));
      *out = v > UINT16_MAX ? UINT16_MAX : (int32_t)v;
      return NULL;
    }
    default:
      return VM_OBJ_SCALAR_GET(*out, in);
  }
}

/**
 * @brief Reads field `i` and saturates it to the field's limit. A held value is reported once, until a pass finds
 * every value in range.
 * @param[in]  b    The block
 * @param[in]  op   The table row
 * @param[in]  d    The block's state (its HELD flag)
 * @param[in]  i    The field index
 * @param[out] out  The field's value, saturated
 * @param[out] held Set to true when the value was held to its limit; not written otherwise
 * @return The error of reading the input, else NULL
 */
static err_h field_get(vm_block_h b, const vm_dev_op_t* op, vm_block_device_data_t* d, uint8_t i, int32_t* out,
                       bool* held) {
  float shown = 0;
  ERR_TRY(field_read(b, op, d, i, out, &shown));
  const int32_t v = limited(op, i, *out);
  if (v == *out) {
    return NULL;
  }
  *held = true;
  if (!(d->flags & VM_DEV_F_HELD)) {
    d->flags |= VM_DEV_F_HELD;
    const float unit = op->scale[i] > 0.0f ? op->scale[i] : 1.0f;
    const int32_t lo = limited(op, i, INT32_MIN);
    vm_exec_report(ERR_NEW(ERR_VM_DEV_HELD, .block_idx = b->cfg.block_idx, .field = i,
                    .value = op->scale[i] > 0.0f ? shown : (float)*out, .min = (float)lo / unit,
                    .max = (float)op->lim[i] / unit));
  }
  *out = v;
  return NULL;
}

/**
 * @brief Packs the fields into the operation's packed argument struct (little-endian, the wire form).
 * @param[in]  op  The table row
 * @param[in]  v   The fields' values, one per argument field
 * @param[out] out The packed bytes, at least VM_DEV_ARGS_BYTES long
 * @return The packed length in bytes
 */
static uint32_t args_pack(const vm_dev_op_t* op, const int32_t* v, uint8_t* out) {
  uint32_t n = 0;
  for (uint8_t i = 0; i < op->nfield; i++) {
    const uint8_t size = ftype_size(op->ftype[i]);
    memcpy(out + n, &v[i], size);  // little-endian: the low bytes
    n += size;
  }
  return n;
}

/**
 * @brief Calls the block's device: the op on its side, the fields packed as its payload; a read's answer into `result`.
 * @param[in]  d      The block's state (the device)
 * @param[in]  op     The table row
 * @param[in]  v      The fields' values
 * @param[out] result The answer's values as the device sent them (a read's), may be NULL for a write
 * @return The device's error, ERR_RANGE for an answer of another size than the row's result
 */
static err_h call(const vm_block_device_data_t* d, const vm_dev_op_t* op, const int32_t* v, uint8_t* result) {
  uint8_t args[VM_DEV_ARGS_BYTES];
  const uint32_t len = args_pack(op, v, args);
  uint8_t buf[OUT_BYTES];
  cmd_out_t out = {.data = buf, .cap = sizeof(buf)};
  const bool read = op->act == VM_DEV_ACT_READ;
  ERR_TRY(sys_device_call((uint8_t)d->device_id, read ? CMD_DIR_READ : CMD_DIR_WRITE, op->op,
                          (cmd_in_t){.data = args, .len = len}, &out));
  if (op->result != VM_DEV_R_NONE) {
    const uint32_t want = result_count(op) * (result_is_u8(op) ? 1u : 4u);
    const uint32_t skip = out.len == want + len ? len : 0;  // the read of a mirror op answers its key first
    ERR_CHECK_RANGE(out.len - skip, want, want);
    memcpy(result, buf + skip, want);
  }
  return NULL;
}

/**
 * @brief Sends the block's idle operation once: the address fields as last sent, the other inputs from the constants.
 * A failed call is reported on the block, and the idle operation is then sent again on a later pass.
 * @param[in]     b The block
 * @param[in,out] d The block's state (its IDLE and SENT flags)
 * @param[in]     c The contract's table
 */
static void idle_send(vm_block_h b, vm_block_device_data_t* d, const vm_dev_contract_t* c) {
  const vm_dev_op_t* op = op_find(c, d->idle_op, CMD_DIR_WRITE);
  int32_t v[VM_DEV_FIELDS_MAX] = {0};
  for (uint8_t i = 0; i < op->nfield; i++) {
    v[i] = i < c->naddr ? d->last[i] : limited(op, i, const_value(op, i, d->idle_k[i - c->naddr]));
  }
  BLOCK_CALL(call(d, op, v, NULL), b);
  if (!vm_block_failed(b)) {
    d->flags |= VM_DEV_F_IDLE;
    d->flags &= (uint8_t)~VM_DEV_F_SENT;  // the next enabled pass sends again
    if (c->idled != NULL) {
      c->idled[d->device_id] = g_vm_pass;
    }
  }
}

VM_HOT void vm_device_run(vm_block_h b, const vm_dev_contract_t* c) {
  vm_block_device_data_t* d = (vm_block_device_data_t*)vm_block_get_custom_data(b);
  const vm_dev_op_t* op = op_find(c, d->op, d->dir);  // checked at load
  const bool en = vm_block_is_enabled(b);
  const bool first = vm_block_first_run(b);
  const bool rising = en && (first || !(d->flags & VM_DEV_F_PREV_EN));
  if (first) {
    d->flags |= VM_DEV_F_RESEND;  // the device may have been reset or in the safe state since `last`
  }
  d->flags = (uint8_t)(en ? (d->flags | VM_DEV_F_PREV_EN) : (d->flags & ~VM_DEV_F_PREV_EN));

  if (!en) {
    if (d->idle_op != 0 && (d->flags & VM_DEV_F_SENT) && !(d->flags & VM_DEV_F_IDLE)) {
      idle_send(b, d, c);
    }
    vm_block_set_eno(b, false);
    return;
  }
  d->flags &= (uint8_t)~VM_DEV_F_IDLE;

  int32_t v[VM_DEV_FIELDS_MAX] = {0};
  bool held = false;
  for (uint8_t i = 0; i < op->nfield; i++) {
    if (!vm_block_check(b, field_get(b, op, d, i, &v[i], &held))) {
      vm_block_set_eno(b, false);
      return;
    }
  }
  if (!held) {
    d->flags &= (uint8_t)~VM_DEV_F_HELD;  // back in range: the next held value is reported again
  }

  bool fired = true;
  if (op->act == VM_DEV_ACT_EDGE) {
    fired = rising;
  } else if (op->act == VM_DEV_ACT_CHANGE) {
    fired = (d->flags & (VM_DEV_F_SENT | VM_DEV_F_RESEND)) != VM_DEV_F_SENT ||
            vm_dev_idled(c->idled, (uint8_t)d->device_id) || memcmp(v, d->last, sizeof(int32_t) * op->nfield) != 0;
  }
  if (!fired) {
    vm_block_set_eno(b, op->act != VM_DEV_ACT_EDGE);
    return;
  }

  uint8_t result[OUT_BYTES] = {0};  // the answer as the device sent it (little-endian)
  err_h err = call(d, op, v, result);
  if (err != NULL && op->act == VM_DEV_ACT_READ &&
      (err_find(err, ERR_WATCH_NO_VALUE) != NULL || err_find(err, ERR_WATCH_STALE) != NULL)) {
    // A remote device's copy is not there yet, or not fresh: the outputs stay as they are.
    err_free(err);
    vm_block_set_eno(b, false);
    return;
  }
  BLOCK_CALL(err, b);
  if (vm_block_failed(b)) {
    vm_block_set_eno(b, false);
    return;
  }
  if (op->act == VM_DEV_ACT_READ) {
    for (uint8_t i = 0; i < b->cfg.q_cnt; i++) {
      vm_obj_h q = vm_block_get_outputs(b)[i];
      if (result_is_u8(op)) {
        const uint8_t r = result[i];
        BLOCK_CALL(VM_OBJ_SET_SCALAR(r, q), b);
      } else if (op->rscale[i] > 0.0f) {
        int32_t r;
        memcpy(&r, result + i * sizeof(r), sizeof(r));
        const float f = (float)r / op->rscale[i];
        BLOCK_CALL(VM_OBJ_SET_SCALAR(f, q), b);
      } else {
        int32_t r;
        memcpy(&r, result + i * sizeof(r), sizeof(r));
        BLOCK_CALL(VM_OBJ_SET_SCALAR(r, q), b);
      }
    }
  } else {
    memcpy(d->last, v, sizeof(d->last));
    d->flags = (uint8_t)((d->flags | VM_DEV_F_SENT) & ~VM_DEV_F_RESEND);
  }
  vm_block_set_eno(b, !vm_block_failed(b));
}

bool vm_device_check(vm_block_h b, const vm_dev_contract_t* c) {
  vm_block_device_data_t d;
  memcpy(&d, vm_block_get_custom_data(b), sizeof(d));
  if (d.device_id >= SYS_DEVICE_ID_NONE || d.dir > CMD_DIR_WRITE) {  // a device ID is a u8; SYS_DEVICE_ID_NONE: none
    return false;
  }
  const vm_dev_op_t* op = op_find(c, d.op, d.dir);
  if (op == NULL || b->cfg.in_cnt > op->nfield) {
    return false;
  }
  if (b->cfg.q_cnt > result_count(op)) {
    return false;
  }
  if (d.idle_op == 0) {
    return true;
  }
  // an idle operation: a send, on the same address fields (the ones last sent)
  const vm_dev_op_t* idle = op_find(c, d.idle_op, CMD_DIR_WRITE);
  if (idle == NULL || op->act == VM_DEV_ACT_READ || idle->act == VM_DEV_ACT_READ) {
    return false;
  }
  if (op->nfield < c->naddr || idle->nfield < c->naddr) {
    return false;
  }
  for (uint8_t i = 0; i < c->naddr; i++) {
    if (idle->ftype[i] != op->ftype[i]) {
      return false;
    }
  }
  return true;
}
