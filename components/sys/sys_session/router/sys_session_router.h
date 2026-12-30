/**
 * @file sys_session_router.h
 * @brief Remote interface of sys_session: the ops under the root key MODULE_ID_SESSION (packed, little-endian).
 *        The router registers itself (ROUTER_MODULE_REGISTER).
 */
#pragma once

#include <stdint.h>

#include "router_table.h"
#include "sys_session.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Ops under the root key MODULE_ID_SESSION = 0x2C (sys_session.md, "Remote"), packed, little-endian;
 * contract_session.json names them. Never renumber. The router registers itself (ROUTER_MODULE_REGISTER). */

/** @brief ID value: this board's id and its name */
typedef struct __attribute__((packed)) {
  uint8_t board_id;  /**< Kept in NVS, the board's a tick after the write */
  char name[16];     /**< 1..15 printable ASCII characters, NUL-terminated; empty: the default name (board_id.h) */
} sys_session_id_args_t;

/** @brief ATTACH's head: then the modules of a client's sub-ports, a u8 each (sys_session_attach). */
typedef struct __attribute__((packed)) {
  uint8_t provider;          /**< A framed provider, id below 0x80 */
  sys_session_flag_e flags;  /**< SYS_SESSION_SAFETY or 0 */
  uint16_t deadman_ms;       /**< 0: none */
} sys_session_attach_args_t;

/** @brief DETACH: the provider. */
typedef struct __attribute__((packed)) {
  uint8_t provider;
} sys_session_detach_args_t;

/** @brief FORWARD's head: target board id, then the inner request `[key][dir][op][args...]`. */
typedef struct __attribute__((packed)) {
  uint8_t board_id; /**< Open board session to forward to (1..0xEF) */
} sys_session_forward_args_t;

/** @brief The modules in a row of PEERS: the most sub-ports of a session (CONFIG_SYS_SESSION_PORTS is at most this). */
#define SYS_SESSION_INFO_MODULES 8u

/** @brief A session as PEERS sends it: one row of its answer. */
typedef struct __attribute__((packed)) {
  uint8_t provider;     /**< The provider it runs over */
  uint8_t open;         /**< 1 = both hellos passed */
  uint8_t peer_id;      /**< Its id, from its hello; CMD_SRC_NONE before it */
  uint8_t safety;       /**< 1: its end is a safety event */
  uint32_t build_id;    /**< Its firmware's build, from its hello; 0 from a client */
  uint16_t deadman_ms;  /**< This board's dead-man's time of it: the silence that ends it; 0: none */
  uint16_t open_seq;    /**< The number of its opening, counted over all sessions; 0: not open */
  uint8_t modules[SYS_SESSION_INFO_MODULES]; /**< The client's modules, as ATTACH listed them, then 0 */
} sys_session_info_t;

/**
 * @brief The table, once: X(P, OP_NAME, op code, key_t, value_t, flags) (cmd_table.h). Sides: ID RW (the write
 * is the board's a tick later: its id with its name); PEERS R (the answer is a u8 count, then a row per session);
 * ATTACH W (the head, then the modules); DETACH W; FORWARD W (a board's request, answered raw). They are frames
 * of the board's record, replayed at every start.
 */
#define SESSION_OPERATIONS(X, P)                                              \
  X(P, OP_ID,      0x01, cmd_none_t, sys_session_id_args_t,      0)           \
  X(P, OP_PEERS,   0x02, cmd_none_t, sys_session_info_t,         0)           \
  X(P, OP_ATTACH,  0x03, cmd_none_t, sys_session_attach_args_t,  0)           \
  X(P, OP_DETACH,  0x04, cmd_none_t, sys_session_detach_args_t,  0)           \
  X(P, OP_FORWARD, 0x05, cmd_none_t, sys_session_forward_args_t, 0)

CMD_TABLE_DECLARE(SESSION)

/** @brief The sessions and this board's id, under the root key MODULE_ID_SESSION. */
ROUTER_MODULE_DECLARE(sys_session_router);

#ifdef __cplusplus
}
#endif
