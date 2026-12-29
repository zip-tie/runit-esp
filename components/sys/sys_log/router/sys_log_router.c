/**
 * @file sys_log_router.c
 * @brief The handlers of the log module's ops: CONFIG (read and set) and ERRORS (the history, by index).
 */
#include "sys_log_router.h"

#include "sys_log.h"

ROUTER_READ(LOG, OP_CONFIG) {
  sys_log_get(value);
  return NULL;
}

ROUTER_SETTER(LOG, OP_CONFIG, sys_log_set)

ROUTER_READ_OUT(LOG, OP_ERRORS) {
  uint8_t reply[1 + ERR_RECORD_MAX];
  uint32_t total = 0;
  const uint32_t len = sys_log_error_get(args->index, reply + 1, &total);
  // An index past the end is not an error (history may be empty or shorter than asked): just total, no record.
  reply[0] = (uint8_t)total;
  return cmd_reply(out, reply, 1u + len);
}

/** @brief The ops of this router: CONFIG (read and write) and ERRORS (read). */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY(LOG, OP_CONFIG),
    ROUTER_ENTRY_R(LOG, OP_ERRORS),
};

ROUTER_MODULE(sys_log_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_LOG, sys_log_router)
