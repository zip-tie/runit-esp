/**
 * @file sys_session_router.c
 * @brief Remote interface of sys_session (router/sys_session_router.h): maps SESSION_OPERATIONS onto
 *        sys_session_* and self-registers under MODULE_ID_SESSION.
 */
#include "sys_session_router.h"

#include "board_id.h"
#include "kconfig/sys_session.h"
#include "router_queue.h"
#include "sys_session_internal.h"

ROUTER_READ(SESSION, OP_ID) {
  SESSION_value_OP_ID_t id = {.board_id = board_id()};
  board_name(id.name);
  return cmd_append(out, &id, sizeof(id));
}

ROUTER_WRITE(SESSION, OP_ID) {
  return board_id_save(args->board_id, args->name);
}

// PEERS: u8 count, then rows of its value, one per session.
ROUTER_READ(SESSION, OP_PEERS) {
  SESSION_value_OP_PEERS_t list[CONFIG_SYS_SESSION_MAX];
  const uint8_t count = sys_session_list(list);
  ERR_TRY(cmd_append(out, &count, sizeof(count)));
  return cmd_append(out, list, count * sizeof(list[0]));
}

// ATTACH: the head, then a u8 module per sub-port.
ROUTER_WRITE_TAIL(SESSION, OP_ATTACH) {
  return sys_session_attach(args->provider, args->deadman_ms, args->flags, tail, tail_len);
}

ROUTER_WRITE(SESSION, OP_DETACH) {
  return sys_session_detach(args->provider);
}

// FORWARD: [board_id u8][inner request...]; calls `board_id` over its open session and returns its raw answer so a
// client can drive another board without detaching this board's own session with it. Only a client's (or this board's own):
// a board's would go on to a third board, or come back to it.
ROUTER_WRITE_TAIL(SESSION, OP_FORWARD) {
  ERR_CHECK(args->board_id >= CMD_SRC_BOARD_FIRST && args->board_id <= CMD_SRC_BOARD_LAST && tail_len >= 2u,
            ERR_BAD_ARG);
  // The command itself is looked at: a stored record of this board that a board ran may forward.
  const cmd_req_t* origin = router_origin();
  ERR_CHECK(origin == NULL || origin->req[0] != MODULE_ID_SESSION || origin->src < CMD_SRC_BOARD_FIRST ||
                origin->src > CMD_SRC_BOARD_LAST,
            ERR_SESSION_RELAY, .src = origin->src, .dst = args->board_id);
  uint32_t ans_len = 0;
  ERR_TRY(sys_session_request_wait(args->board_id, (cmd_in_t){tail, tail_len}, 0, 0, out->data, out->cap, &ans_len));
  out->len = ans_len;
  return NULL;
}

/** @brief The ops this router serves: ROUTER_ENTRY gives an op its read and write, _R read only, _W write only */
static const router_op_t k_ops[] = {
    ROUTER_ENTRY(SESSION, OP_ID),
    ROUTER_ENTRY_R(SESSION, OP_PEERS),
    ROUTER_ENTRY_W(SESSION, OP_ATTACH),
    ROUTER_ENTRY_W(SESSION, OP_DETACH),
    ROUTER_ENTRY_W(SESSION, OP_FORWARD),
};

ROUTER_MODULE(sys_session_router, k_ops)

ROUTER_MODULE_REGISTER(MODULE_ID_SESSION, sys_session_router)
