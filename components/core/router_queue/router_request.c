/**
 * @file router_request.c
 * @brief This board's calls (router_queue.h, router_queue.md "Calls"): a command out of the router's port to the port
 * its caller names, its answer to a callback, its timeout, the wait.
 */

#include <string.h>

#include "board_timer.h"
#include "err_record.h"
#include "kconfig/errors.h"
#include "kconfig/router_queue.h"
#include "router_queue.h"
#include "router_queue_internal.h"
#include "utils.h"

/** @brief A waited call's own limit past its timeout: the timer's tick and the answer's way. */
#define WAIT_MARGIN_MS 50u

/**
 * @brief A call out of the router's port, waiting for its answer.
 */
typedef struct {
  bool used;                         /**< The slot holds a call */
  uint8_t req_len;                   /**< Bytes of `req` kept */
  uint16_t seq;                      /**< The call's seq, echoed by its answer */
  data_matrix_port_id_t to;          /**< The port the request went out to */
  TickType_t deadline;               /**< The tick count (compared by the difference) when the timer fails it */
  router_done_f cb;                  /**< The answer's callback; NULL: nobody wants it */
  void* ctx;                         /**< Given to `cb` */
  uint8_t req[CONFIG_ERRORS_RECORD_REQ_MAX];  /**< The request, kept for the record */
} call_t;

/** @brief Guards the call slots and the seq; held for a few instructions only. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/** @brief The calls out, the seq of the next one, and the timer that fails the overdue ones. */
static struct {
  call_t calls[CONFIG_ROUTER_CALLS];  /**< The slots */
  uint16_t seq;                       /**< The last seq given out */
  board_timer_t timer;                /**< Runs on_tick every BOARD_TIMER_STEP_MS */
} s_call;

/* ----------------------------------------------------------------------------
 * Ending a call: taken out of its slot under the lock by whoever ends it, then its callback
 * ------------------------------------------------------------------------- */

/** @brief How take_call picks the call to take out of its slot. */
typedef enum {
  BY_SEQ,  // its seq and port (the answer, a waiter that gave up, a request that did not go out)
  BY_TO,   // its port (the link behind it ended)
  BY_DUE,  // the tick count now (its deadline passed)
} take_e;

/**
 * @brief Takes the first matching call out of its slot, under s_lock, so only one ender gets it.
 * @param by   How to match: BY_SEQ, BY_TO or BY_DUE.
 * @param to   The port to match (BY_SEQ, BY_TO).
 * @param key  The seq (BY_SEQ) or the tick count (BY_DUE); unused for BY_TO.
 * @param[out] out The call, when one is taken.
 * @return true when a call was taken.
 */
static bool take_call(take_e by, data_matrix_port_id_t to, uint32_t key, call_t* out) {
  bool found = false;
  U_CRITICAL_GUARD(&s_lock);
  for (uint32_t i = 0; i < CONFIG_ROUTER_CALLS && !found; i++) {
    call_t* c = &s_call.calls[i];
    found = c->used && (by == BY_SEQ  ? c->seq == key && c->to == to
                        : by == BY_TO ? c->to == to
                                      : (int32_t)(key - c->deadline) >= 0);
    if (found) {
      *out = *c;
      c->used = false;
    }
  }
  return found;
}

/**
 * @brief Ends a call that was taken out of its slot: calls its callback with OK and the answer's data, or with ERROR and
 * this board's record of `err`. Frees `err`.
 * @param c      The call, already taken out.
 * @param status ROUTER_STATUS_OK or ROUTER_STATUS_ERROR.
 * @param err    The error for ERROR, owned: freed here.
 * @param data   The answer's data for OK.
 * @param len    Bytes in `data`.
 */
static void finish_call(const call_t* c, uint8_t status, err_h err, const uint8_t* data, uint32_t len) {
  const cmd_req_t cmd = {.req = c->req, .req_len = c->req_len, .seq = c->seq, .src = CMD_SRC_SELF};
  uint8_t record[ERR_RECORD_MAX];
  if (status == ROUTER_STATUS_ERROR) {
    data = record;
    len = err_record_cmd(&cmd, err, record, sizeof(record));
  }
  if (c->cb != NULL) {
    err_report(c->cb(c->ctx, &cmd, status, data, len));
  }
  err_free(err);
}

void router_request_answer(data_matrix_port_id_t from, const cmd_hdr_t* hdr, const uint8_t* body, uint32_t len) {
  call_t call;
  if (!take_call(BY_SEQ, from, hdr->seq, &call)) {
    return;  // late: the call ended already
  }
  if (!(hdr->type & CMD_TYPE_STATUS)) {
    finish_call(&call, ROUTER_STATUS_OK, NULL, body, len);
    return;
  }
  finish_call(&call, ROUTER_STATUS_ERROR, router_remote_chain(body, len, hdr->src, hdr->seq), NULL, 0);
}

err_h router_remote_chain(const uint8_t* record, uint32_t len, uint8_t board, uint16_t seq) {
  err_h chain = NULL;
  err_free(err_record_parse(record, len, &chain));
  return ERR_WRAP(chain, ERR_REMOTE, .board = board, .seq = seq);
}

void router_request_fail_to(data_matrix_port_id_t to) {
  call_t call;
  while (take_call(BY_TO, to, 0, &call)) {
    finish_call(&call, ROUTER_STATUS_ERROR, ERR_NEW(ERR_ROUTER_CALL_DOWN, .port = to), NULL, 0);
  }
}

/**
 * @brief The calls' timer: ends every call past its deadline with ERR_ROUTER_CALL_TIMEOUT.
 * @param arg Unused.
 */
static void on_tick(void* arg) {
  (void)arg;
  call_t call;
  while (take_call(BY_DUE, 0, (uint32_t)xTaskGetTickCount(), &call)) {
    finish_call(&call, ROUTER_STATUS_ERROR, ERR_NEW(ERR_ROUTER_CALL_TIMEOUT, .port = call.to, .seq = call.seq), NULL,
                0);
  }
}

void router_request_init(void) {
  board_timer_init(&s_call.timer, on_tick, NULL);
  board_timer_start(&s_call.timer, BOARD_TIMER_STEP_MS);
}

/* ----------------------------------------------------------------------------
 * Making a call
 * ------------------------------------------------------------------------- */

/**
 * @brief The timeout a call uses: the caller's, or CONFIG_ROUTER_CALL_TIMEOUT_MS for 0.
 * @param timeout_ms The caller's timeout, 0 for the default.
 * @return The timeout in milliseconds.
 */
static uint32_t timeout_or_default(uint32_t timeout_ms) {
  return timeout_ms > 0 ? timeout_ms : CONFIG_ROUTER_CALL_TIMEOUT_MS;
}

/**
 * @brief Makes a call out of the router's port: keeps it in a free slot under a new seq, then sends it as
 * [hdr REQUEST][req after its key]. A send that finds no port ends the call again.
 * @param to         The port the request goes to.
 * @param req        The request: [key][dir][...], 2..CMD_DATA_MAX + 1 bytes.
 * @param flags      ROUTER_FLAG_URGENT, or 0.
 * @param timeout_ms The timeout, already defaulted.
 * @param cb         The answer's callback, may be NULL.
 * @param ctx        Given to `cb`.
 * @param[out] seq   The call's seq, for a waiter that may have to end the call itself.
 * @return NULL when sent, or its link ended meanwhile (the callback has the end); ERR_BAD_ARG, ERR_FULL (no free slot),
 *         ERR_ROUTER_NO_PORT (the port is not registered).
 */
static err_h call_out(data_matrix_port_id_t to, cmd_in_t req, uint8_t flags, uint32_t timeout_ms, router_done_f cb,
                      void* ctx, uint16_t* seq) {
  ERR_CHECK(req.data != NULL && req.len >= 2u && req.len <= CMD_DATA_MAX + 1u, ERR_BAD_ARG);
  call_t call = {.used = true, .to = to, .cb = cb, .ctx = ctx,
                 .deadline = xTaskGetTickCount() + MSEC(timeout_ms)};
  call.req_len = (uint8_t)(req.len < sizeof(call.req) ? req.len : sizeof(call.req));
  memcpy(call.req, req.data, call.req_len);
  bool kept = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    for (uint32_t i = 0; i < CONFIG_ROUTER_CALLS && !kept; i++) {
      if (!s_call.calls[i].used) {
        call.seq = ++s_call.seq;
        s_call.calls[i] = call;
        kept = true;
      }
    }
  }
  ERR_CHECK(kept, ERR_FULL, .max = CONFIG_ROUTER_CALLS);
  *seq = call.seq;

  uint8_t frame[CMD_HEAD + req.len - 1u];
  const cmd_hdr_t hdr = {
      .type = (uint8_t)(CMD_TYPE(CMD_REQUEST) | (flags & ROUTER_FLAG_URGENT)),
      .src = CMD_SRC_NONE,
      .key = req.data[0],
      .seq = call.seq,
  };
  memcpy(frame, &hdr, CMD_HEAD);
  memcpy(frame + CMD_HEAD, req.data + 1, req.len - 1u);
  if (data_matrix_send_to(&router_port, to, CMD_SEND_NOWAIT | (flags & CMD_SEND_URGENT), frame, sizeof(frame)) ||
      !take_call(BY_SEQ, to, call.seq, &call)) {
    return NULL;  // sent, or its link ended meanwhile: the callback has the end
  }
  return ERR_NEW(ERR_ROUTER_NO_PORT, .port = to);
}

err_h router_request(data_matrix_port_id_t to, cmd_in_t req, uint8_t flags, uint32_t timeout_ms, router_done_f cb,
                     void* ctx) {
  uint16_t seq = 0;
  return call_out(to, req, flags, timeout_or_default(timeout_ms), cb, ctx, &seq);
}

/* ----------------------------------------------------------------------------
 * Waiting for a call: a flag the callback sets, and a limit of the waiter's own
 * ------------------------------------------------------------------------- */

/** @brief The state of a router_request_wait: where the answer goes, and whether the callback has run. */
typedef struct {
  TaskHandle_t task;  /**< The waiting task, woken by the callback */
  uint8_t* buf;       /**< The caller's answer buffer */
  uint32_t cap;       /**< Bytes `buf` holds */
  uint32_t* len;      /**< Receives the answer's bytes */
  err_h err;          /**< The call's error, NULL for an answer */
  /** Atomics only; set by the callback last: until then `w` is the callback's, after it the waiter's again. */
  bool done;
} waiter_t;

/**
 * @brief The callback of router_request_wait: copies the answer into the waiter's buffer or keeps its error, then sets
 * `done` and wakes the waiter.
 * @param ctx    The waiter_t.
 * @param cmd    Unused.
 * @param status ROUTER_STATUS_OK or ROUTER_STATUS_ERROR.
 * @param data   The answer, or the error record.
 * @param len    Bytes in `data`.
 * @return NULL.
 */
static err_h wait_done(void* ctx, const cmd_req_t* cmd, uint8_t status, const uint8_t* data, uint32_t len) {
  (void)cmd;
  waiter_t* w = ctx;
  if (status != ROUTER_STATUS_OK) {
    err_free(err_record_parse(data, len, &w->err));
    if (w->err == NULL) {
      w->err = ERR_NEW(ERR_BAD_ARG);
    }
  } else if (len > w->cap) {
    w->err = ERR_NEW(ERR_CMD_BAD_LEN, .got = (uint16_t)len, .need = (uint16_t)w->cap);
  } else {
    memcpy(w->buf, data, len);
    *w->len = len;
  }
  const TaskHandle_t task = w->task;
  __atomic_store_n(&w->done, true, __ATOMIC_RELEASE);
  xTaskNotifyGive(task);  // a notification another one ate is no harm: the waiter looks at `done`
  return NULL;
}

/**
 * @brief Sleeps until the callback sets `done`, at most `limit` ticks. Another wake (an urgent command's, a timer's) is
 * no end: the flag is.
 * @param w     The waiter whose `done` flag is watched.
 * @param limit The most ticks to wait.
 * @return true when `done` is set, false when the limit passed first.
 */
static bool wait_flag(const waiter_t* w, TickType_t limit) {
  const TickType_t start = xTaskGetTickCount();
  while (!__atomic_load_n(&w->done, __ATOMIC_ACQUIRE)) {
    const TickType_t spent = xTaskGetTickCount() - start;
    if (spent >= limit) {
      return false;
    }
    (void)ulTaskNotifyTake(pdTRUE, limit - spent);
  }
  return true;
}

err_h router_request_wait(data_matrix_port_id_t to, cmd_in_t req, uint8_t flags, uint32_t timeout_ms, void* buf,
                          uint32_t cap, uint32_t* len) {
  /* The timer ends the call in its time; a waiter on a task that timer or the answer needs (the board timers' task, the
   * RX task of the link) ends it itself, a margin later. */
  waiter_t w = {.task = xTaskGetCurrentTaskHandle(), .buf = buf, .cap = cap, .len = len};
  const uint32_t ms = timeout_or_default(timeout_ms);
  uint16_t seq = 0;
  call_t call;
  ERR_TRY(call_out(to, req, flags, ms, wait_done, &w, &seq));
  if (!wait_flag(&w, MSEC(ms + WAIT_MARGIN_MS)) && take_call(BY_SEQ, to, seq, &call)) {
    return ERR_NEW(ERR_ROUTER_CALL_TIMEOUT, .port = to, .seq = seq);  // taken out here: no callback touches `w`
  }
  (void)wait_flag(&w, portMAX_DELAY);  // a call's end under way on another task says done
  return w.err;
}
