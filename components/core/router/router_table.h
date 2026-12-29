/**
 * @file router_table.h
 * @brief A module's router written from its op table (cmd_table.h), the one way to write a module's commands: the
 * handlers typed by the table, a getter or setter of the module bound in one line, the rows of router_op_t from the
 * names. The op's code is the table's n. A handler's `in` is the payload only (router_call_op strips [dir][code]).
 * @usage #define PWRM_OPERATIONS(X, P) X(P, OP_PSU, 0x03, cmd_none_t, sys_power_psu_t, 0) ...
 *        CMD_TABLE_DECLARE(PWRM)
 *        ROUTER_GETTER(PWRM, OP_PSU, sys_power_manager_get_psu)
 *        ROUTER_SETTER(PWRM, OP_PSU, sys_power_manager_set_psu)
 *        ROUTER_READ_OUT(PWRM, OP_MATRIX) { ... }  // a handler with logic of its own
 *        static const router_op_t k_ops[] = {ROUTER_ENTRY(PWRM, OP_PSU), ROUTER_ENTRY_R(PWRM, OP_MATRIX), ...};
 *        ROUTER_MODULE(sys_power_manager_router, k_ops)
 */

#pragma once

#include "cmd_table.h"
#include "router.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The read handler of op OP_NAME: its body sees `args` (the key, P_key_OP_NAME_t) and fills `value`
 * (P_value_OP_NAME_t), which is the answer (and sees `c`, the ctx: NULL from the root). */
#define ROUTER_READ(P, name) CMD_HANDLER_VALUE(P##_r_##name, void, P##_key_##name##_t, P##_value_##name##_t)

/** @brief ROUTER_READ of an op whose answer is not one value (rows, data): its body sees `args` and writes `out` itself. */
#define ROUTER_READ_OUT(P, name) CMD_HANDLER(P##_r_##name, void, P##_key_##name##_t)

/** @brief The write handler of op OP_NAME: its body sees `args` (the value, P_value_OP_NAME_t) and `out`. */
#define ROUTER_WRITE(P, name) CMD_HANDLER(P##_w_##name, void, P##_value_##name##_t)

/**
 * @brief The write handler of op OP_NAME whose payload is its value (the head, packed) and then bytes of any number: a
 * name, data. Its body sees `args` (the head, in place), `tail`, `tail_len` and `out` (CMD_HANDLER_TAIL). What the
 * tail must be (not empty, as long as a field of the head says) is the body's to check.
 * @usage ROUTER_WRITE_TAIL(NVS, OP_APPEND) { return nvs_append(args->file, tail, tail_len); }
 */
#define ROUTER_WRITE_TAIL(P, name) CMD_HANDLER_TAIL(P##_w_##name, void, P##_value_##name##_t)

/**
 * @brief The read of op OP_NAME as the module's getter `err_h get(P_value_OP_NAME_t* out)`: no key, the value answered.
 * @usage ROUTER_GETTER(PWRM, OP_STATUS, sys_power_manager_get_status)
 */
#define ROUTER_GETTER(P, name, get) \
  ROUTER_READ(P, name) {            \
    return get(value);              \
  }

/**
 * @brief The write of op OP_NAME as the module's setter `err_h set(const P_value_OP_NAME_t* value)`.
 * @usage ROUTER_SETTER(PWRM, OP_PSU, sys_power_manager_set_psu)
 */
#define ROUTER_SETTER(P, name, set) \
  ROUTER_WRITE(P, name) {           \
    return set(args);               \
  }

/** @brief The row of op OP_NAME in the module's router_op_t table, with both sides. */
#define ROUTER_ENTRY(P, name)   {P##_##name, P##_r_##name, P##_w_##name}
/** @brief The row of op OP_NAME in the module's router_op_t table, with its read side only. */
#define ROUTER_ENTRY_R(P, name) {P##_##name, P##_r_##name, NULL}
/** @brief The row of op OP_NAME in the module's router_op_t table, with its write side only. */
#define ROUTER_ENTRY_W(P, name) {P##_##name, NULL, P##_w_##name}

#ifdef __cplusplus
}
#endif
