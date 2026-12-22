/**
 * @file sys_event_stream_router.c
 * @brief The router of the event stream: FOLLOW and UNFOLLOW from a peer, passed to sys_event_stream.
 */
#include "sys_event_stream_router.h"

#include "router_queue.h"
#include "sys_event_stream.h"

/** @brief FOLLOW (write): the peer that sends it follows the filter in args (sys_event_stream_follow). */
ROUTER_WRITE(EVENT_STREAM, OP_FOLLOW) {
  uint8_t peer;
  ERR_TRY(router_origin_peer(&peer));
  return sys_event_stream_follow(peer, args);
}

/** @brief UNFOLLOW (write): the peer that sends it stops following the filter in args (sys_event_stream_unfollow). */
ROUTER_WRITE(EVENT_STREAM, OP_UNFOLLOW) {
  uint8_t peer;
  ERR_TRY(router_origin_peer(&peer));
  sys_event_stream_unfollow(peer, args);
  return NULL;
}

/** @brief The ops this router serves: FOLLOW and UNFOLLOW, both writes. */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY_W(EVENT_STREAM, OP_FOLLOW),
    ROUTER_ENTRY_W(EVENT_STREAM, OP_UNFOLLOW),
};

ROUTER_MODULE(sys_event_stream_router, k_ops)
ROUTER_MODULE_REGISTER(MODULE_ID_SYS_EVENT, sys_event_stream_router)
