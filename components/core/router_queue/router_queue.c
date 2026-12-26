/**
 * @file router_queue.c
 * @brief The router's queue and port (router_queue.h): the rings that router_inject fills, the port's frames in, the
 * tasks that route the queued commands (the work task, the peer task and the urgent one), the turn of the normal
 * commands, the lanes of the modules whose commands another task runs, and router_run_urgent.
 */

#include "router_queue.h"
#include "kconfig/errors.h"
#include "kconfig/router_queue.h"
#include "err_record.h"
#include "err_sink.h"
#include "router_queue_internal.h"

ERR_MODULE_DEFINE(MODULE_ID_ROUTER_QUEUE, ERR_ROUTER_QUEUE_MAP)

#define REQ_MIN_BYTES 2u                   // a root key and the direction
#define REQ_MAX_BYTES (CMD_DATA_MAX + 1u)  // a frame's body and the key of its header

_Static_assert(CONFIG_ROUTER_WORK_QUEUE_SIZE % 4 == 0, "ROUTER_WORK_QUEUE_SIZE must be a multiple of 4");
_Static_assert(CONFIG_ROUTER_PEER_QUEUE_SIZE % 4 == 0, "ROUTER_PEER_QUEUE_SIZE must be a multiple of 4");
_Static_assert(CONFIG_ROUTER_URGENT_QUEUE_SIZE % 4 == 0, "ROUTER_URGENT_QUEUE_SIZE must be a multiple of 4");
_Static_assert(ERR_RECORD_MAX <= CMD_DATA_MAX, "an error record must fit an answer");

U_RINGBUFFER_PSRAM_DEFINE(router_work_rb, CONFIG_ROUTER_WORK_QUEUE_SIZE, RINGBUF_TYPE_NOSPLIT);
U_RINGBUFFER_PSRAM_DEFINE(router_peer_rb, CONFIG_ROUTER_PEER_QUEUE_SIZE, RINGBUF_TYPE_NOSPLIT);
U_RINGBUFFER_DEFINE(router_urgent_rb, CONFIG_ROUTER_URGENT_QUEUE_SIZE, RINGBUF_TYPE_NOSPLIT);
U_TASK_DEFINE(router_work_task_h, CONFIG_ROUTER_WORK_TASK_STACK);
U_TASK_DEFINE(router_peer_task_h, CONFIG_ROUTER_PEER_TASK_STACK);
U_TASK_DEFINE(router_urgent_task_h, CONFIG_ROUTER_URGENT_TASK_STACK);

/** @brief The turn: held by the task whose normal command runs. Taken with no other lock held (router_turn_resume). */
U_MUTEX_DEFINE(router_turn);

/**
 * @brief A queued command: this header, then its request [key][dir]... Its answer goes to `done`, else to the port `port`.
 */
typedef struct {
  router_done_f done;          /**< Where the answer goes; NULL: to `port` */
  void* ctx;                   /**< Given to `done` */
  uint16_t seq;                /**< The sender's seq */
  uint8_t src;                 /**< The sender's id (cmd_req_t.src) */
  uint8_t flags;               /**< ROUTER_FLAG_* */
  data_matrix_port_id_t port;  /**< The port it came from (done NULL); 0: none */
} item_t;

/** @brief The dispatch state: the fn waiting for the urgent task, the seq of the board's own commands, the lanes. */
static struct {
  void (*urgent_fn)(void);     /**< router_run_urgent: the fn waiting to run, NULL when none */
  uint16_t inject_seq;         /**< The seq of the board's own commands */
  router_lane_key_t* lanes;    /**< The modules with a lane: set before app_main, only read after it */
} s_dispatch;

/**
 * @brief One answer buffer per task (they run at the same time): the answer's header, then its data. What the urgent
 * task needs, its ring and its buffer, is in internal RAM.
 */
static U_PSRAM_BSS uint8_t s_buf_work[CMD_FRAME_MAX];
static U_PSRAM_BSS uint8_t s_buf_peer[CMD_FRAME_MAX];
static uint8_t s_buf_urgent[CMD_FRAME_MAX];

/** @brief The command the calling router task is routing; NULL between commands. Per task. */
static __thread const cmd_req_t* s_route;

/** @brief Where the calling task is with the turn. Per task. */
static __thread enum {
  TURN_NONE,    // it runs no normal command
  TURN_HELD,    // its command has the turn
  TURN_PASSED,  // its command gave the turn away: it waited for another board, or only its answer is left to send
} s_turn;

static void port_in(data_matrix_port_t* self, data_matrix_port_id_t from, uint8_t flags, cmd_in_t head, cmd_in_t body);

data_matrix_port_t router_port = {.id = ROUTER_PORT, .in = port_in};

/* ----------------------------------------------------------------------------
 * Reporting
 * ------------------------------------------------------------------------- */

/**
 * @brief Ends a command's chain: logs it with the command ("cmd src f0 seq 7 flags 00 req 02 02 00") and hands it to the
 * error sink with the command (its record goes to the errors stream). Frees nothing: err_report_ex does.
 * @param cmd The command the chain belongs to.
 * @param err The chain, owned: reported and freed.
 */
static void report_cmd(const cmd_req_t* cmd, err_h err) {
  char ctx[48 + 3 * CONFIG_ERRORS_RECORD_REQ_MAX + 4];
  int pos = snprintf(ctx, sizeof(ctx), "cmd src %02x seq %u flags %02x req", cmd->src, cmd->seq, cmd->flags);
  uint32_t shown = cmd->req_len < CONFIG_ERRORS_RECORD_REQ_MAX ? cmd->req_len : CONFIG_ERRORS_RECORD_REQ_MAX;
  for (uint32_t i = 0; i < shown && pos > 0 && (size_t)pos < sizeof(ctx); i++) {
    pos += snprintf(ctx + pos, sizeof(ctx) - pos, " %02x", cmd->req[i]);
  }
  if (shown < cmd->req_len && pos > 0 && (size_t)pos < sizeof(ctx)) {
    snprintf(ctx + pos, sizeof(ctx) - pos, " ...");
  }
  err_report_ex(err, ctx, cmd);
}

/* ----------------------------------------------------------------------------
 * The turn: normal commands run one at a time, but for the time one waits for another board
 * ------------------------------------------------------------------------- */

void router_turn_pass(void) {
  if (s_turn == TURN_HELD) {
    s_turn = TURN_PASSED;
    (void)xSemaphoreGive(router_turn);
  }
}

void router_turn_resume(void) {
  if (s_turn == TURN_PASSED) {
    (void)xSemaphoreTake(router_turn, portMAX_DELAY);
    s_turn = TURN_HELD;
  }
}

/* ----------------------------------------------------------------------------
 * Queue: router_inject
 * ------------------------------------------------------------------------- */

/** @brief Wakes the urgent task: a command in its ring, or a fn to run. */
static void wake_urgent(void) {
  xTaskNotifyGive(router_urgent_task_h);
}

/**
 * @brief The ring a command waits in: urgent ones have theirs, and so have the normal ones of other boards.
 * @param item The command's header.
 * @return The ring.
 */
static RingbufHandle_t ring_of(const item_t* item) {
  if (item->flags & ROUTER_FLAG_URGENT) {
    return router_urgent_rb;
  }
  return cmd_src_is_board(item->src) ? router_peer_rb : router_work_rb;
}

/**
 * @brief Copies a command into its ring (ring_of): its request, after `key` when it came in a frame.
 * @param item The command's header (done, ctx, seq, src, flags, port).
 * @param key  The request's key when it came in a frame, NULL when `req` holds the whole request.
 * @param req  The request, or its body after the key.
 * @param req_len Bytes in `req`.
 * @return NULL when queued; ERR_ROUTER_FRAME_LEN (too short or too long), ERR_ROUTER_QUEUE_FULL (no room in the ring).
 */
static err_h enqueue(const item_t* item, const uint8_t* key, const uint8_t* req, uint32_t req_len) {
  const uint32_t head = key != NULL ? 1u : 0u;
  ERR_CHECK_IN_RANGE(head + req_len, REQ_MIN_BYTES, REQ_MAX_BYTES, ERR_ROUTER_FRAME_LEN, .src = item->src,
                     .len = (uint16_t)(head + req_len), .max = REQ_MAX_BYTES);
  const bool urgent = (item->flags & ROUTER_FLAG_URGENT) != 0;
  RingbufHandle_t rb = ring_of(item);
  void* slot = NULL;
  ERR_CHECK(xRingbufferSendAcquire(rb, &slot, sizeof(*item) + head + req_len, 0) == pdTRUE, ERR_ROUTER_QUEUE_FULL,
            .src = item->src, .urgent = urgent);
  uint8_t* at = slot;
  memcpy(at, item, sizeof(*item));
  if (key != NULL) {
    at[sizeof(*item)] = *key;
  }
  memcpy(at + sizeof(*item) + head, req, req_len);
  xRingbufferSendComplete(rb, slot);
  if (urgent) {
    wake_urgent();
  }
  return NULL;
}

err_h router_inject(cmd_in_t req, uint8_t flags, router_done_f done, void* ctx) {
  ERR_CHECK(req.data != NULL, ERR_BAD_ARG);
  const item_t item = {
      .done = done,
      .ctx = ctx,
      .seq = __atomic_fetch_add(&s_dispatch.inject_seq, 1, __ATOMIC_RELAXED),
      .src = CMD_SRC_SELF,
      .flags = flags,
  };
  return enqueue(&item, NULL, req.data, req.len);
}

/* ----------------------------------------------------------------------------
 * The port: frames in, answers to the port a request came from
 * ------------------------------------------------------------------------- */

/**
 * @brief Writes an answer's header: the request's key and seq, its status and its URGENT flag; src is left for the
 * session to set.
 * @param[out] at     CMD_HEAD bytes.
 * @param key         The request's key.
 * @param seq         The request's seq.
 * @param status      ROUTER_STATUS_OK or ROUTER_STATUS_ERROR.
 * @param flags       The request's ROUTER_FLAG_*.
 */
static void answer_head(uint8_t* at, uint8_t key, uint16_t seq, uint8_t status, uint8_t flags) {
  const cmd_hdr_t hdr = {
      .type = (uint8_t)(CMD_TYPE(CMD_ANSWER) | (status == ROUTER_STATUS_ERROR ? CMD_TYPE_STATUS : 0u) |
                        (flags & ROUTER_FLAG_URGENT)),
      .src = CMD_SRC_NONE,
      .key = key,
      .seq = seq,
  };
  memcpy(at, &hdr, CMD_HEAD);
}

/**
 * @brief Rejects a request the queue refused: answers it with ERROR at once (NOWAIT; not a NOREPLY one) and reports it.
 * Runs on the sender's task.
 * @param to   The port the request came from.
 * @param hdr  The request's header.
 * @param body The request's body after the header's key.
 * @param len  Bytes in `body`.
 * @param err  The refusal, owned: reported.
 */
static void reject(data_matrix_port_id_t to, const cmd_hdr_t* hdr, const uint8_t* body, uint32_t len, err_h err) {
  uint8_t req[CONFIG_ERRORS_RECORD_REQ_MAX];  // [key][body], as much as a record keeps
  const uint32_t n = len < sizeof(req) - 1u ? len : (uint32_t)sizeof(req) - 1u;
  req[0] = hdr->key;
  memcpy(req + 1, body, n);
  const uint8_t flags = hdr->type & CMD_TYPE_FLAGS;
  const cmd_req_t cmd = {.req = req, .req_len = n + 1u, .seq = hdr->seq, .src = hdr->src, .flags = flags};
  if (!(flags & ROUTER_FLAG_NOREPLY)) {
    uint8_t frame[CMD_HEAD + ERR_RECORD_MAX];
    const uint32_t rec = err_record_cmd(&cmd, err, frame + CMD_HEAD, ERR_RECORD_MAX);
    answer_head(frame, hdr->key, hdr->seq, ROUTER_STATUS_ERROR, flags);
    (void)data_matrix_send_to(&router_port, to, CMD_SEND_NOWAIT | (flags & CMD_SEND_URGENT),
                              (cmd_in_t){frame, CMD_HEAD + rec}, (cmd_in_t){0});
  }
  report_cmd(&cmd, err);
}

/**
 * @brief The router port's input: a REQUEST is queued, an ANSWER ends this board's call; any other frame is ignored.
 * @param self  The router's port.
 * @param from  The port the frame came from.
 * @param flags Unused.
 * @param head  The frame: [cmd_hdr_t][body].
 * @param body  Unused: what comes in is in one part.
 */
static void port_in(data_matrix_port_t* self, data_matrix_port_id_t from, uint8_t flags, cmd_in_t head, cmd_in_t body) {
  (void)self;
  (void)flags;
  (void)body;
  if (head.len < CMD_HEAD) {
    return;
  }
  cmd_hdr_t hdr;
  memcpy(&hdr, head.data, CMD_HEAD);
  const uint8_t* data = head.data + CMD_HEAD;
  const uint32_t len = head.len - CMD_HEAD;
  const uint8_t kind = CMD_KIND_OF(hdr.type);
  if (kind == CMD_ANSWER) {
    router_request_answer(from, &hdr, data, len);
  } else if (kind == CMD_REQUEST) {
    const item_t item = {.seq = hdr.seq, .src = hdr.src, .flags = hdr.type & CMD_TYPE_FLAGS, .port = from};
    err_h err = enqueue(&item, &hdr.key, data, len);
    if (err != NULL) {
      reject(from, &hdr, data, len, err);
    }
  }
}

/* ----------------------------------------------------------------------------
 * Origin, urgent work
 * ------------------------------------------------------------------------- */

const cmd_req_t* router_origin(void) {
  return s_route;
}

uint8_t router_origin_or(uint8_t fallback) {
  return s_route != NULL ? s_route->src : fallback;
}

err_h router_origin_peer(uint8_t* peer) {
  const uint8_t src = router_origin_or(CMD_SRC_NONE);
  ERR_CHECK(src != CMD_SRC_NONE && src != CMD_SRC_SELF, ERR_BAD_ARG);
  *peer = src;
  return NULL;
}

bool router_is_task(void) {
  TaskHandle_t self = xTaskGetCurrentTaskHandle();
  return self == router_work_task_h || self == router_peer_task_h || self == router_urgent_task_h;
}

err_h router_run_urgent(void (*fn)(void)) {
  ERR_CHECK(fn != NULL, ERR_BAD_ARG);
  void (*none)(void) = NULL;
  if (!__atomic_compare_exchange_n(&s_dispatch.urgent_fn, &none, fn, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    ERR_CHECK(none == fn, ERR_BUSY);  // the same fn already waits: it runs once
  }
  wake_urgent();
  return NULL;
}

/* ----------------------------------------------------------------------------
 * Tasks
 * ------------------------------------------------------------------------- */

/**
 * @brief Reads a queued item: its header, and the command in it.
 * @param slot The item: the item_t header, then its request.
 * @param size Bytes in `slot`.
 * @param[out] item The header.
 * @return The command; its request stays in `slot`.
 */
static cmd_req_t read_item(const uint8_t* slot, size_t size, item_t* item) {
  memcpy(item, slot, sizeof(*item));
  return (cmd_req_t){
      .req = slot + sizeof(*item),
      .req_len = (uint32_t)(size - sizeof(*item)),
      .seq = item->seq,
      .src = item->src,
      .flags = item->flags,
  };
}

/**
 * @brief Ends a command: hands its answer to its done (in the turn) or its port (without it), and reports what failed.
 * @param item The command's header.
 * @param cmd  The command.
 * @param err  Its error, owned: reported and freed; NULL: it succeeded.
 * @param[in,out] buf CMD_FRAME_MAX bytes: room for the answer's header, then its data.
 * @param len  Bytes of the answer's data in `buf` (no error).
 */
static void end_command(const item_t* item, const cmd_req_t* cmd, err_h err, uint8_t* buf, uint32_t len) {
  uint8_t* data = buf + CMD_HEAD;
  if ((item->done != NULL || item->port != 0) && !(item->flags & ROUTER_FLAG_NOREPLY)) {
    const uint8_t status = err != NULL ? ROUTER_STATUS_ERROR : ROUTER_STATUS_OK;
    if (err != NULL) {
      len = err_record_cmd(cmd, err, data, ERR_RECORD_MAX);
    }
    if (item->done != NULL) {
      router_turn_resume();
      err_h lost = item->done(item->ctx, cmd, status, data, len);
      if (lost != NULL) {
        report_cmd(cmd, lost);
      }
    } else {
      // Waits for room on the way back, at most the provider's bound (what is not taken is lost), and without the turn:
      // a slow client holds up only the commands behind its own.
      router_turn_pass();
      answer_head(buf, cmd->req[0], cmd->seq, status, item->flags);
      (void)data_matrix_send_to(&router_port, item->port, item->flags & CMD_SEND_URGENT,
                                (cmd_in_t){buf, CMD_HEAD + len}, (cmd_in_t){0});
    }
  }
  if (err != NULL) {
    report_cmd(cmd, err);
  }
}

/**
 * @brief Routes one queued command on the calling task and ends it (end_command).
 * @param slot The queued item: the item_t header, then its request.
 * @param size Bytes in `slot`.
 * @param[out] buf CMD_FRAME_MAX bytes: the answer's header, then its data.
 */
static void process(const uint8_t* slot, size_t size, uint8_t* buf) {
  item_t item;
  const cmd_req_t cmd = read_item(slot, size, &item);
  cmd_out_t out = {.data = buf + CMD_HEAD, .cap = CMD_DATA_MAX};
  s_route = &cmd;
  err_h err = router_route((cmd_in_t){cmd.req, cmd.req_len}, &out);
  s_route = NULL;
  end_command(&item, &cmd, err, buf, out.len);
}

/* ----------------------------------------------------------------------------
 * Lanes: the commands of some modules run on another task
 * ------------------------------------------------------------------------- */

void router_lane_add(router_lane_key_t* entry) {
  entry->next = s_dispatch.lanes;
  s_dispatch.lanes = entry;
}

/**
 * @brief The lane of a queued command's module.
 * @param slot The queued item.
 * @return The lane; NULL when its module has none.
 */
static const router_lane_t* lane_of(const uint8_t* slot) {
  const uint8_t key = slot[sizeof(item_t)];
  const router_lane_key_t* e = s_dispatch.lanes;
  while (e != NULL && e->key != key) {
    e = e->next;
  }
  return e != NULL ? e->lane : NULL;
}

/**
 * @brief Hands a queued command on to its lane, in its turn: what was queued before it has run, and the lane keeps its
 * order. A full lane refuses it. A lane whose task has not started is run here.
 * @param lane The lane.
 * @param slot The queued item.
 * @param size Bytes in `slot`.
 * @param buf  The calling task's answer buffer (process).
 */
static void hand_over(const router_lane_t* lane, const uint8_t* slot, size_t size, uint8_t* buf) {
  if (xRingbufferSend(*lane->rb, slot, size, NO_WAIT) != pdTRUE) {
    item_t item;
    const cmd_req_t cmd = read_item(slot, size, &item);
    end_command(&item, &cmd, ERR_NEW(ERR_ROUTER_QUEUE_FULL, .src = item.src, .urgent = false), buf, 0);
  } else if (!lane->wake()) {
    router_lane_run(lane, buf);
  }
}

void router_lane_run(const router_lane_t* lane, uint8_t buf[CMD_FRAME_MAX]) {
  size_t size = 0;
  uint8_t* slot = NULL;
  while ((slot = xRingbufferReceive(*lane->rb, &size, NO_WAIT)) != NULL) {
    process(slot, size, buf);
    vRingbufferReturnItem(*lane->rb, slot);
  }
}

/**
 * @brief Routes the normal commands of a ring for ever, one at a time, in the order they were queued, each in the turn;
 * the ones of a module with a lane go to it.
 * @param rb  The ring.
 * @param buf The task's answer buffer (process).
 */
static void route_ring(RingbufHandle_t rb, uint8_t* buf) {
  while (true) {
    size_t size = 0;
    uint8_t* slot = xRingbufferReceive(rb, &size, portMAX_DELAY);
    if (slot != NULL) {
      (void)xSemaphoreTake(router_turn, portMAX_DELAY);
      s_turn = TURN_HELD;
      const router_lane_t* lane = lane_of(slot);
      if (lane != NULL) {
        hand_over(lane, slot, size, buf);
      } else {
        process(slot, size, buf);
      }
      router_turn_pass();
      s_turn = TURN_NONE;
      vRingbufferReturnItem(rb, slot);
    }
  }
}

/**
 * @brief The work task: the normal commands of this board and of its clients.
 * @param arg Unused.
 */
static void work_task(void* arg) {
  (void)arg;
  route_ring(router_work_rb, s_buf_work);
}

/**
 * @brief The peer task: the normal commands of other boards. They end on this board, so while the work task waits for
 * another board's answer, that board's commands go on here: two boards never wait for each other.
 * @param arg Unused.
 */
static void peer_task(void* arg) {
  (void)arg;
  route_ring(router_peer_rb, s_buf_peer);
}

/**
 * @brief The urgent task: drains its ring and runs the waiting fn, then sleeps until woken. Draining first takes what
 * was queued before the task started; a wake between the drain and the wait leaves its notification pending, so the
 * wait returns at once. After a fn it looks again before it sleeps: a fn that waits (a call to another board) may have
 * taken the notification of a command queued meanwhile.
 * @param arg Unused.
 */
static void urgent_task(void* arg) {
  (void)arg;
  while (true) {
    size_t size = 0;
    uint8_t* slot = xRingbufferReceive(router_urgent_rb, &size, NO_WAIT);
    while (slot != NULL) {
      process(slot, size, s_buf_urgent);
      vRingbufferReturnItem(router_urgent_rb, slot);
      slot = xRingbufferReceive(router_urgent_rb, &size, NO_WAIT);
    }
    void (*fn)(void) = __atomic_exchange_n(&s_dispatch.urgent_fn, NULL, __ATOMIC_ACQ_REL);
    if (fn != NULL) {
      fn();
      continue;
    }
    (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  }
}

/**
 * @brief The router's constructor, before app_main: starts the router tasks (their stacks and TCBs are static, in
 * U_TASK_DEFINE), registers the router's port and starts the calls' timer.
 */
__attribute__((constructor)) static void router_start(void) {
  U_TASK_START(router_urgent_task_h, urgent_task, NULL, CONFIG_ROUTER_URGENT_TASK_PRIO);
  U_TASK_START(router_work_task_h, work_task, NULL, CONFIG_ROUTER_WORK_TASK_PRIO);
  U_TASK_START(router_peer_task_h, peer_task, NULL, CONFIG_ROUTER_WORK_TASK_PRIO);
  err_boot(data_matrix_register(&router_port));
  router_request_init();
}
