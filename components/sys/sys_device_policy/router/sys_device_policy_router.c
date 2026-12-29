/**
 * @file sys_device_policy_router.c
 * @brief The device fault policy router handlers: exposes OP_POLICY read/write over sys_device_policy.h.
 */

#include "sys_device_policy_router.h"

#include "sys_device.h"

ROUTER_READ(POLICY, OP_POLICY) {
  sys_device_error_policy_t p;
  ERR_CHECK(sys_device_policy_get(args->id, &p), ERR_DEV_NOT_FOUND, .id = args->id);
  value->id = args->id;
  value->policy = p;
  return NULL;
}

ROUTER_WRITE(POLICY, OP_POLICY) {
  const sys_device_error_policy_t p = args->policy;  // out of the packed frame
  return sys_device_policy_set(args->id, &p);
}

/** @brief The ops of this module and their access sides (R: read, W: write), as the table declares them. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY(POLICY, OP_POLICY),
};

ROUTER_MODULE(sys_device_policy_router, k_ops)

ROUTER_MODULE_REGISTER(MODULE_ID_POLICY, sys_device_policy_router)
