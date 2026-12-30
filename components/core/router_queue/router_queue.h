/**
 * @file router_queue.h
 * @brief The commands of this board with their origin and their answers: the queue and the tasks that run them (the
 * work task, the peer task and the urgent one), the router's port in the data matrix, and this board's calls. A command
 * comes from the port (a frame, answered to the port it came from) or from this board's C (router_inject: answered to a
 * callback, router_done_f). The routing itself, the handler type and the op tables are router.h's. router_queue.md.
 */

#pragma once

#include "cmd.h"
#include "cmd_types.h"
#include "data_matrix.h"
#include "errors.h"
#include "router.h"
#include "router_id.h"
#include "router_queue_errors.h"
#include "utils.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ----------------------------------------------------------------------------
 * A command's flags and an answer's status
 * ------------------------------------------------------------------------- */

/**
 * @brief A command's flags (cmd_req_t.flags), the one definition of them. The header's type byte carries them at the bits
 * of CMD_TYPE_FLAGS (cmd.h).
 */
//#ref-enum @alias Request Flags
typedef enum router_flag_e : uint8_t {
  ROUTER_FLAG_URGENT  = 1u << 0,  //@alias Urgent @description Runs on the urgent task, next to normal commands
  ROUTER_FLAG_NOREPLY = 1u << 1,  //@alias No reply @description No answer; a failure goes to the errors stream
} router_flag_e;

/** @brief What an answer is: the header's type byte carries it (cmd.h, CMD_TYPE_STATUS). */
//#ref-enum @alias Response Status
typedef enum router_status_e : uint8_t {
  ROUTER_STATUS_OK = 0,     //@alias OK @description The command succeeded; the answer's data follows
  ROUTER_STATUS_ERROR = 1,  //@alias Error @description The command failed; the answer's data is the error record
} router_status_e;

_Static_assert((ROUTER_FLAG_URGENT | ROUTER_FLAG_NOREPLY) == CMD_TYPE_FLAGS, "the type byte's flags");
_Static_assert((uint8_t)ROUTER_FLAG_URGENT == (uint8_t)CMD_SEND_URGENT,
               "ROUTER_FLAG_URGENT must match CMD_SEND_URGENT");
_Static_assert(ROUTER_STATUS_ERROR << 2 == CMD_TYPE_STATUS, "the type byte's status bit");

/* A command: cmd_req_t (cmd_types.h, in utils: the errors component names it too). */

/**
 * @brief The router's port in the data matrix (data_matrix.md): frames in, [cmd_hdr_t][body]. A REQUEST is run and
 * answered to the port it came from (data_matrix_send_to); an ANSWER ends this board's call it answers (router_request).
 * Linked with the sessions' command sub-ports and the providers that carry commands with no session.
 */
#define ROUTER_PORT DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_ROUTER)

/* ----------------------------------------------------------------------------
 * Commands in, answers out: every command comes with the callback its answer goes to, so the router keeps nothing of
 * who sent it.
 * ------------------------------------------------------------------------- */

/**
 * @brief Where a command's answer goes when it came from C (a module that wants the answer, a call). On the task that
 * ran the command (a router task, a lane's); never for a NOREPLY one. It may wait for room on the way back, at most its
 * own bound.
 * @param ctx     The submitter's.
 * @param cmd     The command answered (its src, seq, flags, request).
 * @param status  router_status_e.
 * @param data    The answer (OK) or the error record (ERROR), in the task's own buffer, valid for the call only: a
 *                callback that frames it copies it with its header into the flat frame it sends out of its stream port.
 * @param len     Bytes in `data`, at most CMD_DATA_MAX.
 * @return NULL; else an error the router reports with the command (the answer is lost: a reader retries).
 */
typedef MUST_USE err_h (*router_done_f)(void* ctx, const cmd_req_t* cmd, router_status_e status, const uint8_t* data,
                                        uint32_t len);

/**
 * @brief Queues a command of the board itself, copied (`req` may go after the call), with src CMD_SRC_SELF and seq from
 * the router's own counter (the actions, the project's start, a watch's read). Never blocks; any task but an ISR.
 * @param[in] req   [key][dir][...], 2..CMD_DATA_MAX + 1 bytes.
 * @param[in] flags ROUTER_FLAG_URGENT, ROUTER_FLAG_NOREPLY.
 * @param[in] done  Where its answer goes; NULL: nowhere.
 * @param[in] ctx   Given to `done`.
 * @return NULL when queued; ERR_BAD_ARG (req.data is NULL), ERR_ROUTER_FRAME_LEN, ERR_ROUTER_QUEUE_FULL.
 */
MUST_USE err_h router_inject(cmd_in_t req, router_flag_e flags, router_done_f done, void* ctx);

/* ----------------------------------------------------------------------------
 * This board's calls: a command run on this board or out of the router's port, its answer to a callback
 * ------------------------------------------------------------------------- */

/**
 * @brief Runs a command at the other end of a link and calls `cb` with its answer, as for a command the router ran.
 * Never blocks, on any task (a device op too). A call slot keeps the call under a new seq, and the request goes out of
 * the router's port to `to` (NOWAIT). The answer, on the task that brings it, ends the call. An ERROR answer's record
 * has ERR_REMOTE{board, seq} before that board's chain. With no answer in time the call ends with ERROR and this board's
 * record of ERR_ROUTER_CALL_TIMEOUT, on the board timers' task. router_request_fail_to(to) ends the calls of a link with
 * ERR_ROUTER_CALL_DOWN, on the caller's task.
 * Every call out is answered. `cb`'s cmd is the call: its request (the first CONFIG_ERRORS_RECORD_REQ_MAX bytes), its
 * seq, src CMD_SRC_SELF.
 * @param[in] to         The port the request goes to (a session's command sub-port, sys_session_port).
 * @param[in] req        The command: [key][dir][code | id + op][args], 2..CMD_DATA_MAX + 1 bytes (the key goes into
 *                       the header).
 * @param[in] flags      ROUTER_FLAG_URGENT, or 0.
 * @param[in] timeout_ms Without an answer this long: ERR_ROUTER_CALL_TIMEOUT; 0: CONFIG_ROUTER_CALL_TIMEOUT_MS.
 * @param[in] cb         The answer; NULL: nobody wants it.
 * @param[in] ctx        Given to `cb`.
 * @return NULL when sent; ERR_BAD_ARG, ERR_FULL, ERR_ROUTER_NO_PORT.
 */
MUST_USE err_h router_request(data_matrix_port_id_t to, cmd_in_t req, router_flag_e flags, uint32_t timeout_ms,
                              router_done_f cb, void* ctx);

/**
 * @brief router_request, waited for: the caller's task sleeps until the call ends, at most its timeout and a margin of
 * its own, so a wait never hangs, also on a task the answer or the timer would need. In a normal command it gives the
 * turn away, for the rest of the handler too (router_turn_resume).
 * @param[in]  to         As router_request.
 * @param[in]  req        As router_request.
 * @param[in]  flags      As router_request.
 * @param[in]  timeout_ms As router_request.
 * @param[out] buf        The answer.
 * @param[in]  cap        Bytes `buf` holds.
 * @param[out] len        The answer's bytes.
 * @return NULL with the answer; its error: ERR_REMOTE{board, seq} over that board's chain, ERR_ROUTER_CALL_TIMEOUT /
 *         _CALL_DOWN, ERR_CMD_BAD_LEN (longer than `cap`), or what router_request returns.
 */
MUST_USE err_h router_request_wait(data_matrix_port_id_t to, cmd_in_t req, router_flag_e flags, uint32_t timeout_ms,
                                   void* buf, uint32_t cap, uint32_t* len);

/**
 * @brief Another board's error record as a chain under ERR_REMOTE{board, seq}: the chain below is that board's, so
 * the error policy's walk stops at it. What a cut record holds is kept (err_record_parse).
 * @param record The record (an ERROR answer, a watch's entry, a remote device's frame).
 * @param len    Its bytes.
 * @param board  The board it came from.
 * @param seq    The request it answers, 0 for none.
 * @return The chain (the caller ends it).
 */
MUST_USE err_h router_remote_chain(const uint8_t* record, uint32_t len, uint8_t board, uint16_t seq);

/**
 * @brief Ends every call that went out to `to` with ERR_ROUTER_CALL_DOWN: the link behind it ended (a session's end).
 * @param[in] to The port.
 */
void router_request_fail_to(data_matrix_port_id_t to);

/* ----------------------------------------------------------------------------
 * Origin
 * ------------------------------------------------------------------------- */

/**
 * @brief The command the calling task is routing, valid until its handler returns. Inside a replay: the outer one.
 * @return The origin; NULL on a task that routes no command.
 */
const cmd_req_t* router_origin(void);

/**
 * @brief Who sent the command the calling task is routing (cmd_req_t.src).
 * @param[in] fallback The answer on a task that routes no command
 * @return Its CMD_SRC_*, CMD_SRC_SELF for the board's own, or `fallback`.
 */
uint8_t router_origin_or(uint8_t fallback);

/**
 * @brief The peer that sent the command the calling task is routing: for an op that keeps something for its sender.
 * @param[out] peer The peer's id, a board's or a client's; not written on an error
 * @return NULL; ERR_BAD_ARG when no peer sent it: the board's own command, one nobody signed, or no command at all.
 * @usage uint8_t peer; ERR_TRY(router_origin_peer(&peer)); return sys_watch_add(args, read, peer);
 */
MUST_USE err_h router_origin_peer(uint8_t* peer);

/**
 * @brief Whether the caller runs on a router task (work, peer or urgent): what waits for an answer must not run there.
 * @return true on a router task
 */
bool router_is_task(void);

/* ----------------------------------------------------------------------------
 * The turn: normal commands run one at a time, but for the time one waits for another board
 * ------------------------------------------------------------------------- */

/**
 * @brief Takes the turn back when the calling command gave it away in a router_request_wait; else nothing. For a handler
 * that routes further commands itself, before each one (a stored record's replay). Call it with no lock held: it waits
 * for the command that has the turn, and that one may want the lock.
 */
void router_turn_resume(void);

/* ----------------------------------------------------------------------------
 * Lanes: the normal commands of some modules run on another task
 * ------------------------------------------------------------------------- */

/**
 * @brief A lane: a queue of the normal commands of the modules registered on it (ROUTER_LANE_REGISTER), run by the task
 * of its owner. For modules whose commands wait for what that task holds for long: there they wait for nothing, and
 * hold up nobody else's. A router task takes them out of its ring in their turn and hands them on, so they come after
 * all that was queued before them and keep their order; what was queued after them may run before them.
 */
typedef struct {
  const RingbufHandle_t* rb;  /**< Its queue, RINGBUF_TYPE_NOSPLIT; a full one refuses (ERR_ROUTER_QUEUE_FULL) */
  bool (*wake)(void);         /**< Wakes the task, which calls router_lane_run; false: it has not started yet, and the
                                   router task runs the command itself */
} router_lane_t;

/** @brief A module on a lane (ROUTER_LANE_REGISTER). */
typedef struct router_lane_key {
  uint8_t key;                   /**< The module's number: its root key */
  const router_lane_t* lane;     /**< Its lane */
  struct router_lane_key* next;  /**< The router's */
} router_lane_key_t;

/** @brief Puts a module on a lane. Before app_main only (ROUTER_LANE_REGISTER); `entry` is kept. */
void router_lane_add(router_lane_key_t* entry);

/**
 * @brief The normal commands of module `id` run on `lane` (a const router_lane_t*). At file scope, next to its
 * ROUTER_MODULE_REGISTER. Its urgent commands and a stored record's still run on the task that routes them.
 * @usage ROUTER_LANE_REGISTER(MODULE_ID_SCREEN, &sys_render_lane)
 */
#define ROUTER_LANE_REGISTER(id, lane_)                                        \
  __attribute__((constructor)) static void router__lane_##id(void) {           \
    static router_lane_key_t s_entry = {.key = (uint8_t)(id), .lane = (lane_)}; \
    router_lane_add(&s_entry);                                                 \
  }

/**
 * @brief Runs what waits in a lane, in order, and answers it as a router task does: the answer to a port may wait for
 * room on the way back. On the lane's task, with no lock held.
 * @param[in]  lane The lane.
 * @param[out] buf  The task's buffer for an answer.
 */
void router_lane_run(const router_lane_t* lane, uint8_t buf[CMD_FRAME_MAX]);

/* ----------------------------------------------------------------------------
 * Urgent work: what must not wait behind a command (the safe state of sys_system)
 * ------------------------------------------------------------------------- */

/**
 * @brief Runs `fn` on the urgent task, soon, once: called again before it ran, it still runs once. Any task or a
 * timer callback, not an ISR. `fn` may block on I/O.
 * @return NULL when queued; ERR_BUSY (another fn waits to run).
 */
MUST_USE err_h router_run_urgent(void (*fn)(void));

#ifdef __cplusplus
}
#endif
