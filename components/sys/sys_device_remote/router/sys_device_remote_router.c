/**
 * @file sys_device_remote_router.c
 * @brief The command router of the remote devices module: SUBSCRIBE and UNSUBSCRIBE of a device of this board, the
 * subscriber being the sender of the command.
 */

#include "sys_device_remote_router.h"

#include "router_queue.h"

/* The subscriber is who sent the command: no peer names another. */
ROUTER_WRITE(REMOTE, OP_SUBSCRIBE) {
  uint8_t peer;
  ERR_TRY(router_origin_peer(&peer));
  return sys_device_remote_subscribe(args->id, peer);
}

ROUTER_WRITE(REMOTE, OP_UNSUBSCRIBE) {
  uint8_t peer;
  ERR_TRY(router_origin_peer(&peer));
  sys_device_remote_unsubscribe(args->id, peer);
  return NULL;
}

/** @brief The router's ops: SUBSCRIBE and UNSUBSCRIBE, both writes. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_W(REMOTE, OP_SUBSCRIBE),
    ROUTER_ENTRY_W(REMOTE, OP_UNSUBSCRIBE),
};

ROUTER_MODULE(sys_device_remote_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_REMOTE, sys_device_remote_router)
