/**
 * @file vm_block_device.c
 * @brief The engine of the device blocks: the body that runs a device operation, and the load-time check of a block.
 */
#include "vm_exec.h"
#include "vm_block_device.h"

#include <math.h>
#include <string.h>

#include "sys_sensor_errors.h"
#include "sys_watch_errors.h"
#include "utils.h"
#include "vm_blocks.h"

/** @brief The size of the answer buffer: the largest answer, a mirror read's key and two i32. */
#define OUT_BYTES (VM_DEV_ARGS_BYTES + 4u * VM_DEV_RESULTS_MAX)

/**
 * @brief Finds the row of an operation on one side: the READ rows are the read side, the others the write side.
 * @param[in] c   The contract's table
 * @param[in] op  The operation ID
 * @param[in] dir The side: CMD_DIR_READ or CMD_DIR_WRITE
 * @return The row, or NULL when the contract has no such operation on that side
 */
static const vm_dev_op_t* op_find(const vm_dev_contract_t* c, uint16_t op, cmd_dir_e dir) {
  for (uint8_t i = 0; i < c->count; i++) {
    if (c->ops[i].op == op && (c->ops[i].act == VM_DEV_ACT_READ) == (dir == CMD_DIR_READ)) {
      return &c->ops[i];
    }
  }
  return NULL;
}

/** @brief Counts the outputs a read operation fills. */
static uint8_t result_count(const vm_dev_op_t* op) {
  uint8_t n = 0;
  while (n < VM_DEV_RESULTS_MAX && op->rtype[n] != VM_DEV_F_NONE) {
    n++;
  }
  return n;
}

/**
 * @brief The wire size of a field.
 * @param[in] t The field type, vm_dev_ftype_e
 * @return 1, 2 or 4
 */
static uint8_t ftype_size(uint8_t t) {
  switch (t) {
    case VM_DEV_F_U8:
    case VM_DEV_F_I8:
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
  if (op->ftype[i] == VM_DEV_F_F32) {
    f *= op->scale[i];
    int32_t bits;
    memcpy(&bits, &f, sizeof(bits));
    return bits;
  }
  float lo = -2147483520.0f, hi = 2147483520.0f;
  switch (op->ftype[i]) {
    case VM_DEV_F_U8:
      lo = 0, hi = UINT8_MAX;
      break;
    case VM_DEV_F_B:
      lo = 0, hi = 1;
      break;
    case VM_DEV_F_I8:
      lo = INT8_MIN, hi = INT8_MAX;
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
  if (lim <= 0 || op->ftype[i] == VM_DEV_F_F32) {
    return v;
  }
  const bool is_signed = op->ftype[i] == VM_DEV_F_I8 || op->ftype[i] == VM_DEV_F_I16 || op->ftype[i] == VM_DEV_F_I32;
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
    case VM_DEV_F_I8: {
      int32_t v = 0;
      ERR_TRY(VM_OBJ_SCALAR_GET(v, in));
      *out = v > INT8_MAX ? INT8_MAX : v < INT8_MIN ? INT8_MIN : v;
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
  if (!(d->flags & VM_DEV_FLAG_HELD)) {
    d->flags |= VM_DEV_FLAG_HELD;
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
  uint32_t want = 0;
  for (uint8_t i = 0; i < result_count(op); i++) {
    want += ftype_size(op->rtype[i]);
  }
  if (want != 0u) {
    const uint32_t skip = out.len == want + len ? len : 0;  // the read of a mirror op answers its key first
    ERR_CHECK_RANGE(out.len - skip, want, want);
    memcpy(result, buf + skip, want);
  }
  return NULL;
}

/** @brief What a block runs. */
typedef struct {
  const vm_dev_op_t* op;    /**< Its operation */
  const vm_dev_op_t* idle;  /**< Its idle operation; not read when the state names none */
  uint8_t naddr;            /**< Leading fields the idle operation takes as last sent */
  vm_pass_t* idled;         /**< vm_dev_contract_t.idled */
} run_t;

/**
 * @brief Sends the block's idle operation once: the address fields as last sent, the other inputs from the constants.
 * A failed call is reported on the block, and the idle operation is then sent again on a later pass.
 * @param[in]     b The block
 * @param[in,out] d The block's state (its IDLE and SENT flags)
 * @param[in]     r What the block runs
 */
static void idle_send(vm_block_h b, vm_block_device_data_t* d, const run_t* r) {
  const vm_dev_op_t* op = r->idle;
  int32_t v[VM_DEV_FIELDS_MAX] = {0};
  for (uint8_t i = 0; i < op->nfield; i++) {
    v[i] = i < r->naddr ? d->last[i] : limited(op, i, const_value(op, i, d->idle_k[i - r->naddr]));
  }
  BLOCK_CALL(call(d, op, v, NULL), b);
  if (!vm_block_failed(b)) {
    d->flags |= VM_DEV_FLAG_IDLE;
    d->flags &= (uint8_t)~VM_DEV_FLAG_SENT;  // the next enabled pass sends again
    if (r->idled != NULL) {
      r->idled[d->device_id] = g_vm_pass;
    }
  }
}

/** @brief Puts value `i` of an answer, at `at`, on an output: divided by its rscale, a float, else as it is. */
static VM_HOT err_h result_put(const vm_dev_op_t* op, uint8_t i, const uint8_t* at, vm_obj_h q) {
  const vm_dev_ftype_e type = op->rtype[i];
  int32_t v = 0;
  float f = 0;
  if (type == VM_DEV_F_F32) {
    memcpy(&f, at, sizeof(f));
    f = op->rscale[i] > 0.0f ? f / op->rscale[i] : f;
    return VM_OBJ_SET_SCALAR(f, q);
  }
  memcpy(&v, at, ftype_size(type));  // little-endian: the low bytes
  v = type == VM_DEV_F_I8 ? (int8_t)v : type == VM_DEV_F_I16 ? (int16_t)v : v;
  if (op->rscale[i] > 0.0f) {
    f = (type == VM_DEV_F_U32 ? (float)(uint32_t)v : (float)v) / op->rscale[i];
    return VM_OBJ_SET_SCALAR(f, q);
  }
  const uint32_t u = (uint32_t)v;
  return type == VM_DEV_F_U32 ? VM_OBJ_SET_SCALAR(u, q) : VM_OBJ_SET_SCALAR(v, q);
}

/** @brief Whether a read failed only because its value is not there yet: a sensor's first one, or a remote device's copy (none or old). */
static bool not_yet(err_h err) {
  return err_find(err, ERR_SENSOR_NO_VALUE) != NULL || err_find(err, ERR_WATCH_NO_VALUE) != NULL ||
         err_find(err, ERR_WATCH_STALE) != NULL;
}

/** @brief One pass of a device block (vm_device_run). */
static VM_HOT void run(vm_block_h b, vm_block_device_data_t* d, const run_t* r) {
  const vm_dev_op_t* op = r->op;
  const bool en = vm_block_is_enabled(b);
  const bool first = vm_block_first_run(b);
  const bool rising = en && (first || !(d->flags & VM_DEV_FLAG_PREV_EN));
  if (first) {
    d->flags |= VM_DEV_FLAG_RESEND;  // the device may have been reset or in the safe state since `last`
  }
  d->flags = (uint8_t)(en ? (d->flags | VM_DEV_FLAG_PREV_EN) : (d->flags & ~VM_DEV_FLAG_PREV_EN));

  if (!en) {
    if (d->idle_op != 0 && (d->flags & VM_DEV_FLAG_SENT) && !(d->flags & VM_DEV_FLAG_IDLE)) {
      idle_send(b, d, r);
    }
    vm_block_set_eno(b, false);
    return;
  }
  d->flags &= (uint8_t)~VM_DEV_FLAG_IDLE;

  int32_t v[VM_DEV_FIELDS_MAX] = {0};
  bool held = false;
  for (uint8_t i = 0; i < op->nfield; i++) {
    if (!vm_block_check(b, field_get(b, op, d, i, &v[i], &held))) {
      vm_block_set_eno(b, false);
      return;
    }
  }
  if (!held) {
    d->flags &= (uint8_t)~VM_DEV_FLAG_HELD;  // back in range: the next held value is reported again
  }

  bool fired = true;
  if (op->act == VM_DEV_ACT_EDGE) {
    fired = rising;
  } else if (op->act == VM_DEV_ACT_CHANGE) {
    fired = (d->flags & (VM_DEV_FLAG_SENT | VM_DEV_FLAG_RESEND)) != VM_DEV_FLAG_SENT ||
            vm_dev_idled(r->idled, (uint8_t)d->device_id) || memcmp(v, d->last, sizeof(int32_t) * op->nfield) != 0;
  }
  if (!fired) {
    vm_block_set_eno(b, op->act != VM_DEV_ACT_EDGE);
    return;
  }

  uint8_t result[OUT_BYTES] = {0};  // the answer as the device sent it (little-endian)
  err_h err = call(d, op, v, result);
  if (err != NULL && op->act == VM_DEV_ACT_READ && not_yet(err)) {
    err_free(err);  // the outputs stay as they are
    vm_block_set_eno(b, false);
    return;
  }
  BLOCK_CALL(err, b);
  if (vm_block_failed(b)) {
    vm_block_set_eno(b, false);
    return;
  }
  if (op->act == VM_DEV_ACT_READ) {
    const uint8_t* at = result;
    for (uint8_t i = 0; i < b->cfg.q_cnt; i++) {
      BLOCK_CALL(result_put(op, i, at, vm_block_get_outputs(b)[i]), b);
      at += ftype_size(op->rtype[i]);
    }
  } else {
    memcpy(d->last, v, sizeof(d->last));
    d->flags = (uint8_t)((d->flags | VM_DEV_FLAG_SENT) & ~VM_DEV_FLAG_RESEND);
  }
  vm_block_set_eno(b, !vm_block_failed(b));
}

VM_HOT void vm_device_run(vm_block_h b, const vm_dev_contract_t* c) {
  vm_block_device_data_t* d = (vm_block_device_data_t*)vm_block_get_custom_data(b);
  const run_t r = {.op = op_find(c, d->op, d->dir),  // both checked at load
                   .idle = d->idle_op != 0 ? op_find(c, d->idle_op, CMD_DIR_WRITE) : NULL,
                   .naddr = c->naddr,
                   .idled = c->idled};
  run(b, d, &r);
}

/** @brief vm_dev_contract_t.idled of every device whose type has no table here. */
static U_PSRAM_BSS vm_pass_t s_own_idled[SYS_DEVICE_ID_NONE];

VM_HOT void vm_device_op_run(vm_block_h b) {
  vm_block_device_op_data_t* s = (vm_block_device_op_data_t*)vm_block_get_custom_data(b);
  vm_dev_op_t idle = s->row;  // its address, and nothing else
  idle.op = s->device.idle_op;
  idle.act = VM_DEV_ACT_EDGE;
  idle.nfield = s->naddr;
  idle.rtype[0] = VM_DEV_F_NONE;
  // Only a setting takes over: one block's speed after another's Stop. An action (brake) is not undone by those.
  const run_t r = {.op = &s->row, .idle = &idle, .naddr = s->naddr,
                   .idled = s->row.act == VM_DEV_ACT_CHANGE ? s_own_idled : NULL};
  run(b, &s->device, &r);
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

bool vm_device_op_check(vm_block_h b) {
  vm_block_device_op_data_t s;
  memcpy(&s, vm_block_get_custom_data(b), sizeof(s));
  const vm_dev_op_t* op = &s.row;
  if (s.device.device_id >= SYS_DEVICE_ID_NONE || op->op != s.device.op || op->act > VM_DEV_ACT_READ ||
      (op->act == VM_DEV_ACT_READ) != (s.device.dir == CMD_DIR_READ) || op->nfield > VM_DEV_FIELDS_MAX ||
      s.naddr > op->nfield) {
    return false;
  }
  for (uint8_t i = 0; i < op->nfield; i++) {
    const bool scaled = op->scale[i] > 0.0f;  // false for what is no number too
    if (op->ftype[i] == VM_DEV_F_NONE || op->ftype[i] > VM_DEV_F_F32 || (op->ftype[i] == VM_DEV_F_F32 && !scaled)) {
      return false;
    }
  }
  for (uint8_t i = 0; i < VM_DEV_RESULTS_MAX; i++) {
    if (op->rtype[i] > VM_DEV_F_F32) {
      return false;
    }
  }
  return b->cfg.in_cnt <= op->nfield && b->cfg.q_cnt <= result_count(op) &&
         (s.device.idle_op == 0 || op->act != VM_DEV_ACT_READ);
}

VM_BLOCK_TYPE_DEFINE(VM_BLK_DEVICE_OP, 39, .run = vm_device_op_run, .check = vm_device_op_check, .max_in = VM_DEV_FIELDS_MAX,
                     .max_q = VM_DEV_RESULTS_MAX, .state_len = sizeof(vm_block_device_op_data_t));  // any device type's own operation
