/**
 * @file sys_session.h
 * @brief Sessions (sys_session.md): a session is the peer of a framed provider, a board or a client, known by its
 * hello, open once each side has the other's. It is ports of the data matrix: its port, linked both ways with its
 * provider, and a sub-port per module it shows (MODULE_ID_ROUTER: the commands; a stream's module). A frame from the
 * line goes out of the sub-port of its module (a REQUEST or an ANSWER: MODULE_ID_ROUTER, a PUSH: its key); what a
 * sub-port takes goes onto the line with this board's id as src when it has none and, on a PUSH, its seq. Its own are
 * the hello, the ping and its pong, NO_SESSION and the dead-man. No task, no queue: the sender's task and the board
 * timers' task.
 * @usage ERR_TRY(sys_session_attach(provider, 0, 0, (const uint8_t[]){MODULE_ID_ROUTER}, 1));
 *        ERR_TRY(sys_session_port(peer, MODULE_ID_ROUTER, &port));
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cmd.h"
#include "data_matrix.h"
#include "errors.h"
#include "router_queue.h"
#include "sys_session_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------------
 * Wire format, the one place it is assigned (never renumber): the control ops (published to the app by
 * tools/descriptors/generate_enums.py), HELLO's body. The header of every frame, its type byte, kinds and sources
 * are cmd.h's.
 *
 *   control  [hdr CONTROL, src, MODULE_ID_SESSION, 0][op][data]   HELLO: sys_session_hello_t
 * ------------------------------------------------------------------------- */

/** @brief A control frame's op: the first byte after its header. */
//#ref-enum @alias Control op
typedef enum {
  SYS_SESSION_HELLO = 1,       //@alias Hello @description Who I am, whose hello I have and whether the session is open here (src, sys_session_hello_t)
  SYS_SESSION_PING = 2,        //@alias Ping @description Nothing else to send: the session is alive
  SYS_SESSION_NO_SESSION = 3,  //@alias No session @description The sender leaves: the session ends at once, answered by nothing
  SYS_SESSION_PONG = 4,        //@alias Pong @description The answer to a ping: the peer's dead-man hears it
} sys_session_control_e;

/**
 * @brief HELLO's body, the same from both sides: who a board (or client) is (its id is the header's src), and what it
 * has of the session. A side is open once it hears a hello that names its own boot id; a hello of a side not open is
 * answered.
 */
typedef struct __attribute__((packed)) {
  uint32_t boot_id;      /**< Random per boot, never 0: a new one ends the session first (the peer restarted) */
  uint32_t build_id;     /**< The firmware's build: the first 4 bytes of its ELF's SHA-256; 0 from a client */
  uint32_t peer_boot_id; /**< The boot id of the receiver's hello that the sender has; 0: it has none */
  uint8_t open;          /**< 1: the session is open at the sender */
} sys_session_hello_t;

_Static_assert(sizeof(sys_session_hello_t) == 13, "hello");

/* ----------------------------------------------------------------------------
 * Ports, the dead-man
 * ------------------------------------------------------------------------- */

/** @brief A session's port: its own (`module` 0, linked with its provider) or its sub-port of `module`. */
#define SYS_SESSION_PORT(provider, module) DATA_MATRIX_PORT(DATA_MATRIX_PORT_SESSION | (provider), (module))

/** @brief The shortest dead-man time of a session, ms: the silence that ends it; a third of it is the keepalive. */
#define SYS_SESSION_DEADMAN_MIN_MS 150u
/** @brief The longest dead-man time of a session, ms (see SYS_SESSION_DEADMAN_MIN_MS). */
#define SYS_SESSION_DEADMAN_MAX_MS 60000u

/**
 * @brief ATTACH's flags: SYS_SESSION_SAFETY (the end of the session is a safety event: sys_system enters the
 * safe state; else it only ends), SYS_SESSION_SLAVE and SYS_SESSION_MASTER (the peer is a board).
 */
//#ref-defines session_flag @alias Session flags @prefix SYS_SESSION_
#define SYS_SESSION_SAFETY (1u << 0)  //@alias Safety @description The end of the session enters the safe state
#define SYS_SESSION_SLAVE  (1u << 1)  //@alias Slave @description The peer is a board below this one: its sub-ports are the board's and linked as a slave's
#define SYS_SESSION_MASTER (1u << 2)  //@alias Master @description The peer is the board above this one: its sub-ports are the board's and linked as a master's

/**
 * @brief The links of a board's sub-port: SYS_SESSION_IN, the sub-port to its module's port (what the peer
 * sends); SYS_SESSION_OUT, the module's port to the sub-port (what the peer hears).
 */
#define SYS_SESSION_IN  (1u << 0)
/** @brief See SYS_SESSION_IN. */
#define SYS_SESSION_OUT (1u << 1)

/** @brief A row of a board's sub-ports: the module and the links (sys_session_set_boards). */
typedef struct {
  uint8_t module;  /**< The module of the sub-port (MODULE_ID_*) */
  uint8_t ways;    /**< SYS_SESSION_IN, SYS_SESSION_OUT or both */
} sys_session_sub_t;

/**
 * @brief The sub-ports a session of a board gets, and their links, as the board says: for a slave
 * (SYS_SESSION_SLAVE) and for a master (SYS_SESSION_MASTER). Called once, before any such session is attached;
 * the rows are kept, not copied.
 * @param[in] slave    Rows of a slave's session, at most CONFIG_SYS_SESSION_PORTS.
 * @param[in] slave_n  How many.
 * @param[in] master   Rows of a master's session.
 * @param[in] master_n How many.
 * @return NULL; ERR_BAD_ARG for too many rows.
 */
MUST_USE err_h sys_session_set_boards(const sys_session_sub_t* slave, uint32_t slave_n, const sys_session_sub_t* master,
                                      uint32_t master_n);

/* ----------------------------------------------------------------------------
 * Sessions
 * ------------------------------------------------------------------------- */

/**
 * @brief Makes a provider's peer a session: registers its port and its sub-ports and links its port with the
 * provider both ways; when the provider is up, sends the hello. Until each side has the other's hello, only hellos
 * pass. Attaching the same way again does nothing, so a stored record can run at every start.
 * @param[in] provider   A framed provider (SYS_DATA_PROVIDER_STATE_FRAMED), id below 0x80.
 * @param[in] deadman_ms 0: no dead-man, the session never ends by silence; else its time,
 *                       SYS_SESSION_DEADMAN_MIN_MS..SYS_SESSION_DEADMAN_MAX_MS, and the keepalive a third of it.
 * @param[in] flags      SYS_SESSION_SAFETY: the end of the session is a safety event (GONE's `safety`).
 *                       SYS_SESSION_SLAVE or SYS_SESSION_MASTER (not both): the peer is a board; its sub-ports and their
 *                       links are the board's (sys_session_set_boards), `modules` is empty.
 * @param[in] modules    The modules of its sub-ports (MODULE_ID_ROUTER for the commands), at most
 *                       CONFIG_SYS_SESSION_PORTS; none for a board's session.
 * @param[in] n          How many.
 * @return NULL when attached; ERR_FULL, ERR_SESSION_NOT_FRAMED (none, or a raw provider), ERR_BAD_ARG (a
 *         bad time, flag or list, or attached with another), or the data matrix's error.
 */
MUST_USE err_h sys_session_attach(uint8_t provider, uint32_t deadman_ms, uint8_t flags, const uint8_t* modules,
                                  uint32_t n);

/**
 * @brief Ends the session on a provider and takes its ports out of the data matrix (their links go with them).
 * @param[in] provider The provider.
 * @return NULL, attached or not.
 */
MUST_USE err_h sys_session_detach(uint8_t provider);

/**
 * @brief A port of the open session with `peer`: its sub-port of `module` (MODULE_ID_ROUTER: where this board's calls
 * to `peer` go with router_request; a stream's module).
 * @param[in]  peer   A peer's id
 * @param[in]  module A module's number
 * @param[out] port   The port
 * @return NULL; ERR_SESSION_NO_ROUTE{dst} when no open session has that peer or that sub-port
 */
MUST_USE err_h sys_session_port(uint8_t peer, uint8_t module, data_matrix_port_id_t* port);

/**
 * @brief sys_session_port with no error made: for a stream that asks at every packet where its peer is.
 * @param[in]  peer   A peer's id
 * @param[in]  module A module's number
 * @param[out] port   The port; not written when there is none
 * @return false when no open session has that peer or that sub-port
 */
bool sys_session_find(uint8_t peer, uint8_t module, data_matrix_port_id_t* port);

/**
 * @brief A call of this board to `peer`: router_request to its session's command sub-port (sys_session_port of
 * MODULE_ID_ROUTER). Never blocks.
 * @param[in] peer    A peer's id
 * @param[in] req     The command
 * @param[in] flags   ROUTER_FLAG_*
 * @param[in] timeout_ms How long the call waits for its answer
 * @param[in] cb      Called with the answer
 * @param[in] ctx     Passed to `cb`
 * @return NULL when sent (the answer comes to `cb`); ERR_SESSION_NO_ROUTE{dst}, or router_request's error.
 */
MUST_USE err_h sys_session_request(uint8_t peer, cmd_in_t req, uint8_t flags, uint32_t timeout_ms, router_done_f cb,
                                   void* ctx);

/**
 * @brief sys_session_request that waits for the answer: router_request_wait to `peer`'s command sub-port.
 * @param[in] peer       A peer's id
 * @param[in] req        The command
 * @param[in] flags      ROUTER_FLAG_*
 * @param[in] timeout_ms How long to wait for the answer
 * @param[out] buf       Receives the answer
 * @param[in] cap        The size of `buf`
 * @param[out] len       The answer's bytes
 * @return NULL with the answer in `buf` (`*len`); ERR_SESSION_NO_ROUTE{dst}, or router_request_wait's error.
 */
MUST_USE err_h sys_session_request_wait(uint8_t peer, cmd_in_t req, uint8_t flags, uint32_t timeout_ms, void* buf,
                                        uint32_t cap, uint32_t* len);

/**
 * @brief The peer of the open session a port belongs to (its port or a sub-port: a packet's `from`).
 * @param[in]  port The port
 * @param[out] peer Its id
 * @return false when the port is no open session's
 */
bool sys_session_peer(data_matrix_port_id_t port, uint8_t* peer);

/**
 * @brief Whether the open session with `board` runs on a wired provider (SYS_DATA_PROVIDER_STATE_WIRED). Any task.
 * @param[in] board A board
 * @return true when there is a session and it is wired
 */
bool sys_session_wired(uint8_t board);

/**
 * @brief Sets the dead-man of the open session with `peer`: `ms` 0 turns it off, else it is the silence limit and a
 * third of it the keepalive. Any task.
 * @param[in] peer   A peer's id
 * @param[in] ms     0, or SYS_SESSION_DEADMAN_MIN_MS..SYS_SESSION_DEADMAN_MAX_MS
 * @param[in] safety Whether its end is a safety event (SYS_SESSION_SAFETY)
 * @return NULL when set; ERR_BAD_ARG, ERR_SESSION_NO_ROUTE (no open session with `peer`)
 */
MUST_USE err_h sys_session_deadman_set(uint8_t peer, uint32_t ms, bool safety);

/**
 * @brief The dead-man's time of the open session with `peer` in ms; 0: off, or no such session.
 * @param[in] peer A peer's id
 * @return The time in ms
 */
uint32_t sys_session_deadman_get(uint8_t peer);

/**
 * @brief The peer of the open session leaves on purpose (its BYE): the session's dead-man is off, so the silence that
 * follows ends nothing, and SESSION_EV_LEFT with its provider is published (who owns the link may drop it). Any task.
 * @param[in] peer A peer's id
 * @return NULL; ERR_SESSION_NO_ROUTE (no open session with `peer`)
 */
MUST_USE err_h sys_session_leave(uint8_t peer);

/**
 * @brief Sends a command on every open board session except `except` (CMD_SRC_NONE: every board), never answered
 * (NOREPLY). Clients (>= CMD_SRC_CLIENT_FIRST) are skipped. The board that makes it does not run it. NOWAIT, any task.
 * @param[in] req    The command: [key][dir][code | id + op][args], 2..CMD_DATA_MAX + 1 bytes.
 * @param[in] flags  ROUTER_FLAG_URGENT, or 0.
 * @param[in] except Peer to skip (typically origin->src so two boards never echo broadcasts back and forth).
 * @return NULL; ERR_BAD_ARG.
 */
MUST_USE err_h sys_session_broadcast_except(cmd_in_t req, uint8_t flags, uint8_t except);

/**
 * @brief Sends a command on every open board session (sys_session_broadcast_except with CMD_SRC_NONE).
 * @param[in] req   The command, as sys_session_broadcast_except takes it
 * @param[in] flags ROUTER_FLAG_URGENT, or 0
 * @return NULL; ERR_BAD_ARG.
 */
MUST_USE err_h sys_session_broadcast(cmd_in_t req, uint8_t flags);

#ifdef __cplusplus
}
#endif
