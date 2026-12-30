/**
 * @file sys_device_remote.c
 * @brief The remote devices' module: the subscriptions of peers to this board's devices, the frames of this board's
 * remote devices from their boards, and the remote hook that sends a call of a remote device to its board.
 */

#include "sys_device_remote.h"

#include <string.h>

#include "data_matrix.h"
#include "err_record.h"
#include "freertos/ringbuf.h"
#include "kconfig/sys_device_remote.h"
#include "router_queue.h"
#include "stats_counter.h"
#include "sys_device.h"
#include "sys_device_errors.h"
#include "sys_device_events.h"
#include "sys_device_hooks.h"
#include "sys_device_router.h"
#include "sys_event.h"
#include "sys_device_remote_router.h"
#include "sys_session.h"
#include "sys_session_events.h"
#include "sys_watch.h"
#include "utils.h"

ERR_MODULE_DEFINE(MODULE_ID_REMOTE, ERR_SYS_DEVICE_REMOTE_MAP)

#define REQ_HEAD   (1u + sizeof(sys_device_router_hdr_t))   // a device command: [key][dir][id][op u16], then the args
#define ARGS_MAX   (CMD_REQUEST_MAX - REQ_HEAD)             // the args of a call to a remote device: a whole request
#define ANSWER_MAX 16u                                      // a write's answer has no data; a little room anyway
#define DEV_TARGET 1u                                       // the bytes after the dir byte that name the device: its id
#define FRAME_HEAD 2u                                       // a frame: [id][kind], then the data (after its header)
#define OUT_HEAD   (1u + CMD_HEAD)                          // a frame to send, queued: [OUT], its packet's header room
#define IN_HEAD    2u                                       // a frame come in, queued: [IN][board], then the frame

/* The queue's items start with their mark: what came in with IN, what goes out with OUT. */
#define IN  0u
#define OUT 1u

/**
 * @brief A peer subscribed to a device of this board (SUBSCRIBE). The first entry of a device holds its event
 * subscription.
 */
typedef struct {
  bool used;
  bool listens;  // holds `handle`, the device's event subscription
  uint8_t peer;
  uint8_t id;
  uint16_t handle;
} sub_t;

/** @brief The module's state: the subscriptions, and per board whether its "not wired" error went out. Under sys_device_remote_lock. */
static struct {
  sub_t subs[CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS];
  uint32_t not_wired[(CMD_SRC_BOARD_LAST + 32u) / 32u];  // a board's ERR_REMOTE_NOT_WIRED went out: once until wired
} s_rem;

/** @brief Frames the full queue lost, in and out: who queues counts, the task reports. */
static stats_counter_t s_lost;
STATS_COUNTER_REGISTER(STATS_REMOTE_LOST, MODULE_ID_REMOTE, 1, s_lost)  //@alias Events and errors lost between boards @description Events and errors on their way to or from other boards that the full queue could not take

U_MUTEX_DEFINE(sys_device_remote_lock);  // the table and the task's start: short, never held while calling out
U_RINGBUFFER_PSRAM_DEFINE(sys_device_remote_rb, CONFIG_SYS_DEVICE_REMOTE_QUEUE_SIZE, RINGBUF_TYPE_NOSPLIT);
U_TASK_DEFINE(sys_device_remote_task_h, CONFIG_SYS_DEVICE_REMOTE_TASK_STACK);

static void remote_task(void* arg);

/**
 * @brief Starts the module's task at the first subscription, a peer's here or this board's at another one: a board that
 * shares no device spends no stack on it. It is kept from then on.
 * @return NULL when it runs; ERR_NO_MEM, and the next subscription tries again.
 */
static err_h ensure_task(void) {
  U_MUTEX_GUARD(sys_device_remote_lock);
  if (sys_device_remote_task_h == NULL) {
    U_TASK_TRY_START(sys_device_remote_task_h, remote_task, NULL, CONFIG_SYS_DEVICE_REMOTE_TASK_PRIO, U_CORE_IO);
  }
  ERR_CHECK(sys_device_remote_task_h != NULL, ERR_NO_MEM, .size = CONFIG_SYS_DEVICE_REMOTE_TASK_STACK);
  return NULL;
}

/* ----------------------------------------------------------------------------
 * No relay: what another board asks for ends on this board
 * ------------------------------------------------------------------------- */

/**
 * @brief Refuses a board a command that would go on to a third board: a device command naming a remote device of this
 * board. INFO and OPS pass, the registry answers them here. A client's command goes on: it is one board away.
 * @param[in] req The command, [key][dir][id][op u16][args]; one of another module passes
 * @param[in] src Who sent it (CMD_SRC_*)
 * @return NULL; ERR_REMOTE_RELAY{id, board}
 */
static err_h refuse_relay(cmd_in_t req, uint8_t src) {
  if (!cmd_src_is_board(src) || req.len < REQ_HEAD || req.data[0] != MODULE_ID_SYS_DEVICE) {
    return NULL;
  }
  sys_device_router_hdr_t h;
  memcpy(&h, req.data + 1, sizeof(h));  // little-endian target
  sys_device_remote_t where;
  const bool here = h.op == CONTRACT_SYS_DEVICE_OP_INFO || h.op == CONTRACT_SYS_DEVICE_OP_OPS;
  if (here || !sys_device_remote_of(h.id, &where)) {
    return NULL;
  }
  return ERR_NEW(ERR_REMOTE_RELAY, .id = h.id, .board = where.board);
}

/* ----------------------------------------------------------------------------
 * This board's devices: the peers subscribed to them
 * ------------------------------------------------------------------------- */

/**
 * @brief Whether a peer subscribed to device `id` of this board.
 * @param[in] id The device
 * @return true when at least one subscription names it
 */
static bool has_subscriber(uint8_t id) {
  bool any = false;
  U_MUTEX_GUARD(sys_device_remote_lock);
  for (uint32_t i = 0; i < CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS && !any; i++) {
    any = s_rem.subs[i].used && s_rem.subs[i].id == id;
  }
  return any;
}

/**
 * @brief Queues a frame [id][kind][data] for the subscribers of device `id`, to go out of REMOTE. The item keeps the
 * room of its packet's header (the task writes it there and sends the item as it is). Only queues: a reporter may be
 * a timer's task, and the frame goes out from the task. A frame the queue can't take is lost and counted (s_lost).
 * Nothing of a remote device goes out: two boards whose remote devices name each other would send one event round for good.
 * @param[in] id   The device the frame is about
 * @param[in] kind SYS_DEVICE_REMOTE_EVENT or SYS_DEVICE_REMOTE_ERROR
 * @param[in] data The frame's data
 * @param[in] len  Its size in bytes
 */
static void queue_out(uint8_t id, uint8_t kind, const void* data, uint32_t len) {
  sys_device_remote_t where;
  if (sys_device_remote_of(id, &where)) {
    return;
  }
  void* slot = NULL;
  if (xRingbufferSendAcquire(sys_device_remote_rb, &slot, OUT_HEAD + FRAME_HEAD + len, NO_WAIT) != pdTRUE) {
    stats_counter_add(&s_lost, 1);
    return;
  }
  uint8_t* item = slot;
  item[0] = OUT;
  item[OUT_HEAD] = id;
  item[OUT_HEAD + 1u] = kind;
  memcpy(item + OUT_HEAD + FRAME_HEAD, data, len);
  xRingbufferSendComplete(sys_device_remote_rb, slot);
}

/**
 * @brief Listener of an event of a subscribed device (the event task): queues it for the subscribers. The registry's
 * CREATED and REMOVED stay on their board: here they would reach the policy as the alias's own (the alias exists), and
 * it would forget the alias's settings.
 * @param[in] event The event
 * @param[in] ctx   Unused
 * @return NULL
 */
static err_h on_device_event(const sys_event_t* event, void* ctx) {
  (void)ctx;
  if (event->key.tag != SYS_DEVICE_EV_CREATED && event->key.tag != SYS_DEVICE_EV_REMOVED) {
    queue_out((uint8_t)event->key.source, SYS_DEVICE_REMOTE_EVENT, event, sizeof(*event) + event->len);
  }
  return NULL;
}

/**
 * @brief Whether a sweep changed device `id`. SUSPENDED: every device that is there (a look at the flag could be late,
 * after the RESUME, and lose it). RESUMED: not one whose resume failed, it is still suspended. RESET: not one without
 * a RESET, the sweep left it out.
 * @param[in] id  The device
 * @param[in] tag The sweep's event tag (SYS_DEVICE_EV_SUSPENDED, _RESUMED or _RESET)
 * @return true when the device changed
 */
static bool sweep_changed(uint8_t id, uint32_t tag) {
  if (tag == SYS_DEVICE_EV_RESET) {
    return sys_device_has_op(id, CMD_DIR_WRITE, CONTRACT_SYS_DEVICE_OP_RESET);
  }
  sys_device_info_t info = {0};
  err_h err = SYS_DEVICE_GET(id, CONTRACT_SYS_DEVICE, OP_INFO, &info);
  const bool there = err == NULL;
  err_free(err);
  return there && (tag == SYS_DEVICE_EV_SUSPENDED || info.suspended == 0);
}

/**
 * @brief Listener of a sweep of this board (the registry's one event for it, source SYS_DEVICE_ID_NONE, no payload):
 * each followed device it changed gets it as its own, so the board with its alias hears of it. The sweep's own event
 * can't go: there it would read as that board's sweep.
 * @param[in] event The sweep's event
 * @param[in] ctx   Unused
 * @return NULL
 */
static err_h on_sweep(const sys_event_t* event, void* ctx) {
  (void)ctx;
  for (uint32_t i = 0; i < CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS; i++) {
    uint8_t id;
    bool followed;  // one entry per followed device holds its event subscription
    {
      U_MUTEX_GUARD(sys_device_remote_lock);
      followed = s_rem.subs[i].used && s_rem.subs[i].listens;
      id = s_rem.subs[i].id;
    }
    if (followed && sweep_changed(id, event->key.tag)) {
      sys_event_t own = *event;
      own.key.source = id;
      queue_out(id, SYS_DEVICE_REMOTE_EVENT, &own, sizeof(own));
    }
  }
  return NULL;
}

void sys_device_remote_on_error(err_h chain, const cmd_req_t* cmd) {
  if (cmd != NULL) {
    return;  // a command's errors go in its answer, to whoever gave it
  }
  const err_h n = err_find(chain, ERR_DEV_ID);
  if (n == NULL) {
    return;
  }
  const uint8_t id = ERR_DATA(n, ERR_DEV_ID)->id;
  if (!has_subscriber(id)) {
    return;
  }
  uint8_t rec[ERR_RECORD_MAX];
  queue_out(id, SYS_DEVICE_REMOTE_ERROR, rec, err_record(chain, rec, sizeof(rec)));
}

/**
 * @brief Whether a subscription of device `id` holds the event subscription. Called under sys_device_remote_lock.
 * @param[in] id The device
 * @return true when the device's events come here
 */
static bool listener_locked(uint8_t id) {
  bool any = false;
  for (uint32_t i = 0; i < CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS && !any; i++) {
    any = s_rem.subs[i].used && s_rem.subs[i].id == id && s_rem.subs[i].listens;
  }
  return any;
}

/**
 * @brief Frees subscription `i`. When it held the device's event subscription, another peer of the device takes it
 * over; otherwise the subscription is returned to drop outside the lock.
 * @param[in] i Index into s_rem.subs
 * @return The handle of the event subscription to drop, -1 for none. Called under sys_device_remote_lock.
 */
static int sub_free_locked(uint32_t i) {
  sub_t* s = &s_rem.subs[i];
  s->used = false;
  if (!s->listens) {
    return -1;
  }
  s->listens = false;
  for (uint32_t k = 0; k < CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS; k++) {
    if (s_rem.subs[k].used && s_rem.subs[k].id == s->id) {
      s_rem.subs[k].listens = true;  // another peer follows the device: it takes the event subscription
      s_rem.subs[k].handle = s->handle;
      return -1;
    }
  }
  return s->handle;
}

/**
 * @brief Drops an event subscription made by this module, if there is one. Called outside the lock.
 * @param[in] handle The subscription's handle, negative for none
 */
static void drop_listener(int handle) {
  if (handle >= 0) {
    err_report(sys_event_unsubscribe((uint16_t)handle));
  }
}

err_h sys_device_remote_subscribe(uint8_t id, uint8_t peer) {
  ERR_CHECK(peer != CMD_SRC_SELF && peer != CMD_SRC_NONE && peer != CMD_SRC_ALL, ERR_BAD_ARG);
  ERR_CHECK(id < SYS_DEVICE_COUNT, ERR_DEV_BAD_ID, .id = id);  // a device not made yet may be subscribed to
  sys_device_remote_t where = {0};
  ERR_CHECK(!sys_device_remote_of(id, &where), ERR_REMOTE_RELAY, .id = id, .board = where.board);
  data_matrix_port_id_t port = 0;
  ERR_TRY(sys_session_port(peer, MODULE_ID_REMOTE, &port));  // no sub-port REMOTE: the device's frames can't reach it
  ERR_TRY(ensure_task());
  int at = -1;
  bool known = false;
  bool heard = false;
  {
    U_MUTEX_GUARD(sys_device_remote_lock);
    for (uint32_t i = 0; i < CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS; i++) {
      const sub_t* s = &s_rem.subs[i];
      known |= s->used && s->id == id && s->peer == peer;
      at = at < 0 && !s->used ? (int)i : at;
    }
    if (!known && at >= 0) {
      s_rem.subs[at] = (sub_t){.used = true, .peer = peer, .id = id};
    }
    heard = listener_locked(id);
  }
  if (known) {
    return NULL;
  }
  ERR_CHECK(at >= 0, ERR_REMOTE_SUBS_FULL, .id = id, .max = CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS);
  if (heard) {
    return NULL;
  }
  // Nobody hears the device yet: its events, from the event task. Two peers may get here at once: each subscribes to the
  // events, so none counts on a subscription of the other that may still fail, and the second drops its own.
  uint16_t handle = 0;
  err_h err = sys_event_subscribe(
      (sys_event_key_t){.tag = SYS_EVENT_ANY_TAG, .source = id, .channel = SYS_EVENT_ANY_CHANNEL}, on_device_event, NULL,
      SYS_EVENT_RUN_QUEUED_DEVICE, &handle);
  int unused = err == NULL ? (int)handle : -1;
  {
    U_MUTEX_GUARD(sys_device_remote_lock);
    sub_t* s = &s_rem.subs[at];
    const bool same = s->used && s->id == id && s->peer == peer;  // else unsubscribed meanwhile
    if (same && err != NULL) {
      unused = sub_free_locked((uint32_t)at);
    } else if (same && !listener_locked(id)) {
      s->listens = true;
      s->handle = handle;
      unused = -1;
    }
  }
  drop_listener(unused);
  return err;
}

void sys_device_remote_unsubscribe(uint8_t id, uint8_t peer) {
  int handle = -1;
  {
    U_MUTEX_GUARD(sys_device_remote_lock);
    for (uint32_t i = 0; i < CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS; i++) {
      if (s_rem.subs[i].used && s_rem.subs[i].id == id && s_rem.subs[i].peer == peer) {
        handle = sub_free_locked(i);
        break;
      }
    }
  }
  drop_listener(handle);
}

static void frame_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                     cmd_in_t body);

/** @brief The module's port REMOTE (DATA_MATRIX_PORT(MODULE, MODULE_ID_REMOTE)): frames out to a subscriber's session by name, in from the boards. */
static data_matrix_port_t s_port = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_REMOTE), .in = frame_in};

/**
 * @brief Sends a queued frame to the subscribers of its device, on the task. The header [hdr PUSH, MODULE_ID_REMOTE]
 * goes into the room of the packet, and the packet to each subscriber's session (its sub-port MODULE_ID_REMOTE),
 * NOWAIT.
 * @param[in,out] packet The packet: [room of CMD_HEAD][frame]
 * @param[in]     len    Its size in bytes, room included
 */
static void send_out(uint8_t* packet, uint32_t len) {
  const uint8_t* frame = packet + CMD_HEAD;
  const uint8_t id = frame[0];
  uint8_t to[CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS];
  uint32_t n = 0;
  {
    U_MUTEX_GUARD(sys_device_remote_lock);
    for (uint32_t i = 0; i < CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS; i++) {
      if (s_rem.subs[i].used && s_rem.subs[i].id == id) {
        to[n++] = s_rem.subs[i].peer;
      }
    }
  }
  const uint8_t urgent = frame[1] == SYS_DEVICE_REMOTE_ERROR ? CMD_SEND_URGENT : 0u;
  cmd_push_head(packet, MODULE_ID_REMOTE, urgent);
  for (uint32_t i = 0; i < n; i++) {
    data_matrix_port_id_t port = 0;
    err_h err = sys_session_port(to[i], MODULE_ID_REMOTE, &port);
    if (err == NULL) {
      (void)data_matrix_send_to(&s_port, port, (uint8_t)(CMD_SEND_NOWAIT | urgent), (cmd_in_t){packet, len},
                                (cmd_in_t){0});
    }
    err_free(err);  // not reached now: it subscribes again when it is
  }
}

/* ----------------------------------------------------------------------------
 * This board's remote devices: their boards' frames
 * ------------------------------------------------------------------------- */

/**
 * @brief Data matrix callback for a frame from a board, [hdr PUSH, MODULE_ID_REMOTE][id][kind][data], on the RX task:
 * queued, it is published and reported on the task. The board is its src: a frame from anyone else (a client) is
 * dropped, and so is one that comes before this board subscribed to anything (no task yet): nothing asked for it. One
 * the queue can't take is lost and counted (s_lost).
 * @param[in] self   The port (s_port); unused
 * @param[in] from   The sender's port; unused
 * @param[in] flags  The packet's flags; unused
 * @param[in] head   The packet, its command header first
 * @param[in] body   Empty: what comes in is in one part; unused
 */
static void frame_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                     cmd_in_t body) {
  (void)self;
  (void)from;
  (void)flags;
  (void)body;
  cmd_hdr_t hdr;
  if (head.len < CMD_HEAD + FRAME_HEAD) {
    return;
  }
  memcpy(&hdr, head.data, CMD_HEAD);
  const uint8_t src = hdr.src;
  const uint8_t* data = head.data + CMD_HEAD;
  const uint32_t len = head.len - CMD_HEAD;
  if (!cmd_src_is_board(src) || sys_device_remote_task_h == NULL) {
    return;
  }
  void* slot = NULL;
  if (xRingbufferSendAcquire(sys_device_remote_rb, &slot, IN_HEAD + len, NO_WAIT) != pdTRUE) {
    stats_counter_add(&s_lost, 1);
    return;
  }
  uint8_t* item = slot;
  item[0] = IN;
  item[1] = src;
  memcpy(item + IN_HEAD, data, len);
  xRingbufferSendComplete(sys_device_remote_rb, slot);
}

static void send_subscription(uint8_t board, uint8_t remote_id, uint8_t op);

/**
 * @brief The answer of a SUBSCRIBE sent to a board. No answer in the call's time (lost on the way): it is sent again.
 * A refusal (the board's table full, no sub-port REMOTE on its session to this one) is reported about the board; the
 * subscription is sent again when the board is reached again (on_reached). A session gone meanwhile: the board's
 * REACHED sends it again.
 * @param[in] ctx    The board (as a pointer-sized value)
 * @param[in] cmd    The request that was sent
 * @param[in] status ROUTER_STATUS_OK, or the router's status for the failure
 * @param[in] data   The answer's error record, when it failed
 * @param[in] len    Its size in bytes
 * @return NULL
 */
static err_h on_subscribed(void* ctx, const cmd_req_t* cmd, router_status_e status, const uint8_t* data, uint32_t len) {
  if (status == ROUTER_STATUS_OK) {
    return NULL;
  }
  const uint8_t board = (uint8_t)(uintptr_t)ctx;
  err_h chain = NULL;
  err_free(err_record_parse(data, len, &chain));
  if (err_tag(chain) == ERR_ROUTER_CALL_TIMEOUT) {
    err_free(chain);
    send_subscription(board, cmd->req[CMD_REQUEST_HEAD], REMOTE_OP_SUBSCRIBE);  // its args: the id
  } else if (err_tag(chain) == ERR_ROUTER_CALL_DOWN) {
    err_free(chain);
  } else {
    err_report(chain);  // the board's answer: its chain under ERR_REMOTE{board} already (router_request)
  }
  return NULL;
}

/**
 * @brief Sends SUBSCRIBE or UNSUBSCRIBE of a device to its board. Never blocks: a board not reached gets it when it is.
 * With no memory for the task that takes the device's frames, SUBSCRIBE is reported and not sent: it is tried again when
 * the board is reached again.
 * @param[in] board     The device's board
 * @param[in] remote_id The device's ID there
 * @param[in] op        REMOTE_OP_SUBSCRIBE or REMOTE_OP_UNSUBSCRIBE
 */
static void send_subscription(uint8_t board, uint8_t remote_id, uint8_t op) {
  const bool on = op == REMOTE_OP_SUBSCRIBE;
  err_h err = on ? ensure_task() : NULL;
  if (err != NULL) {
    err_report(err);
    return;
  }
  const cmd_in_t req = on ? CMD_REQUEST_WRITE(REMOTE, OP_SUBSCRIBE, .id = remote_id)
                          : CMD_REQUEST_WRITE(REMOTE, OP_UNSUBSCRIBE, .id = remote_id);
  const router_done_f done = on ? on_subscribed : NULL;  // UNSUBSCRIBE: no answer kept
  err_free(sys_session_request(board, req, 0, 0, done, (void*)(uintptr_t)board));
}

/**
 * @brief Handles a frame come in, on the task: the event is published and the error reported as the remote device's
 * local ID, so ON_EVENT, the listeners and its policy answer them. A frame no remote device names (it was removed)
 * ends the board's subscription to it.
 * @param[in] item The queued item: [IN][board][frame]
 * @param[in] len  Its size in bytes
 */
static void take_in(const uint8_t* item, uint32_t len) {
  const uint8_t board = item[1];
  const uint8_t* frame = item + IN_HEAD;
  const uint8_t local = sys_device_find_remote(board, frame[0]);
  if (local == SYS_DEVICE_ID_NONE) {
    send_subscription(board, frame[0], REMOTE_OP_UNSUBSCRIBE);
    return;
  }
  const uint8_t* data = frame + FRAME_HEAD;
  const uint32_t data_len = len - IN_HEAD - FRAME_HEAD;
  if (frame[1] == SYS_DEVICE_REMOTE_EVENT && data_len >= sizeof(sys_event_t)) {
    sys_event_t ev;
    memcpy(&ev, data, sizeof(ev));
    if (data_len == sizeof(ev) + ev.len) {
      ev.key.source = local;
      err_report(sys_event_publish(ev.key, ev.flags | SYS_EVENT_DEFER, data + sizeof(ev), ev.len));
    }
  } else if (frame[1] == SYS_DEVICE_REMOTE_ERROR) {
    err_report(ERR_WRAP(router_remote_chain(data, data_len, board, 0), ERR_DEV_ID, .id = local));
  }
}

/**
 * @brief Listener of CREATED (the event task): a remote device was made, so its board is asked to send its events.
 * @param[in] event The CREATED event; its source is the device
 * @param[in] ctx   Unused
 * @return NULL
 */
static err_h on_created(const sys_event_t* event, void* ctx) {
  (void)ctx;
  sys_device_remote_t where;
  if (sys_device_remote_of((uint8_t)event->key.source, &where)) {
    send_subscription(where.board, where.remote_id, REMOTE_OP_SUBSCRIBE);
  }
  return NULL;
}

/* ----------------------------------------------------------------------------
 * Peers gone and reached
 * ------------------------------------------------------------------------- */

/**
 * @brief Listener of SESSION_GONE: a peer's session ended, so its subscriptions here end (all of them for CMD_SRC_ALL).
 * @param[in] event The event; its source is the peer
 * @param[in] ctx   Unused
 * @return NULL
 */
static err_h on_gone(const sys_event_t* event, void* ctx) {
  (void)ctx;
  const uint8_t peer = (uint8_t)event->key.source;
  const bool all = peer == CMD_SRC_ALL;
  for (uint32_t i = 0; i < CONFIG_SYS_DEVICE_REMOTE_SUBSCRIPTIONS; i++) {
    int handle;
    {
      U_MUTEX_GUARD(sys_device_remote_lock);
      const bool hit = s_rem.subs[i].used && (s_rem.subs[i].peer == peer || all);
      handle = hit ? sub_free_locked(i) : -1;
    }
    drop_listener(handle);
  }
  return NULL;
}

/**
 * @brief Listener of SESSION_REACHED: a session to a peer opened, so the remote devices of that board subscribe there.
 * @param[in] event The event; its source is the peer
 * @param[in] ctx   Unused
 * @return NULL
 */
static err_h on_reached(const sys_event_t* event, void* ctx) {
  (void)ctx;
  const uint8_t peer = (uint8_t)event->key.source;
  for (uint8_t id = 0; id < SYS_DEVICE_COUNT; id++) {
    sys_device_remote_t where;
    if (sys_device_remote_of(id, &where) && where.board == peer) {
      send_subscription(peer, where.remote_id, REMOTE_OP_SUBSCRIBE);
    }
  }
  return NULL;
}

/* ----------------------------------------------------------------------------
 * Calls
 * ------------------------------------------------------------------------- */

/**
 * @brief Maps a failure to reach a board that is gone to ERR_DEV_REMOTE_DOWN of the device. Any other error, and the
 * board's own answer, pass unchanged.
 * @param[in] err       The error of the call, owned: freed here when replaced
 * @param[in] board     The device's board
 * @param[in] remote_id The device's ID there
 * @return `err` unchanged, or ERR_DEV_REMOTE_DOWN
 */
static err_h down(err_h err, uint8_t board, uint8_t remote_id) {
  if (err == NULL || (err_tag(err) != ERR_SESSION_NO_ROUTE && err_tag(err) != ERR_ROUTER_CALL_DOWN)) {
    return err;
  }
  err_free(err);
  return ERR_NEW(ERR_DEV_REMOTE_DOWN, .id = sys_device_find_remote(board, remote_id), .board = board);
}

/**
 * @brief The answer of a write that was not waited for, on the RX task: an OK makes the copies old (sys_watch_stale);
 * a refusal is the device's error, under ERR_DEV_ID (a board that is gone: ERR_DEV_REMOTE_DOWN underneath).
 * @param[in] ctx    The board (as a pointer-sized value)
 * @param[in] cmd    The request that was sent
 * @param[in] status ROUTER_STATUS_OK, or the router's status for the failure
 * @param[in] data   The answer's error record, when it failed
 * @param[in] len    Its size in bytes
 * @return NULL
 */
static err_h on_write_done(void* ctx, const cmd_req_t* cmd, router_status_e status, const uint8_t* data, uint32_t len) {
  const uint8_t board = (uint8_t)(uintptr_t)ctx;
  const cmd_in_t req = {cmd->req, cmd->req_len};
  if (status == ROUTER_STATUS_OK) {
    sys_watch_stale(board, req, DEV_TARGET);
    return NULL;
  }
  const uint8_t remote_id = req.len >= REQ_HEAD ? req.data[2] : SYS_DEVICE_ID_NONE;
  err_h chain = NULL;
  err_free(err_record_parse(data, len, &chain));
  err_report(ERR_WRAP(down(chain, board, remote_id), ERR_DEV_ID, .id = sys_device_find_remote(board, remote_id)));
  return NULL;
}

/**
 * @brief Whether a WIRED device's board is a wired neighbour now. When it is not, ERR_REMOTE_NOT_WIRED is reported
 * once about the board, until the board is wired again, and the call goes the other way (not waited for).
 * @param[in] board The board
 * @return true when the board is wired now
 */
static bool wired_now(uint8_t board) {
  const bool wired = sys_session_wired(board);
  const uint32_t bit = 1u << (board % 32u);
  bool tell;
  {
    U_MUTEX_GUARD(sys_device_remote_lock);
    uint32_t* word = &s_rem.not_wired[board / 32u];
    tell = !wired && !(*word & bit);
    *word = wired ? (*word & ~bit) : (*word | bit);
  }
  if (tell) {
    err_report(ERR_NEW(ERR_REMOTE_NOT_WIRED, .board = board));
  }
  return wired;
}

/**
 * @brief The remote hook (sys_device_set_remote): the call as a device command of its board, with the device's ID
 * there. A WIRELESS read comes from the watch's copy, but a DIRECT one (it takes something or costs: a watch would run
 * it every period) is sent and waited for, as a WIRED call is.
 * @param[in]     where    Where the device is: its board and its ID there
 * @param[in]     dir      cmd_dir_e
 * @param[in]     op       Op number, SYS_DEVICE_OP(contract, n)
 * @param[in]     op_flags The op's SYS_DEVICE_OP_* flags
 * @param[in]     in       The op's payload
 * @param[in,out] out      The answer
 * @return NULL; ERR_REMOTE_RELAY for a board's own command to this device; ERR_DEV_REMOTE_DOWN for a board that is
 * gone, else the answer's error
 */
static err_h call(const sys_device_remote_t* where, cmd_dir_e dir, uint16_t op, sys_device_op_flag_e op_flags,
                  cmd_in_t in, cmd_out_t* out) {
  // The command itself is looked at, not this call: a device or a stored action of this board, set off by another
  // board's command, may use its remote devices.
  const cmd_req_t* origin = router_origin();
  if (origin != NULL) {
    ERR_TRY(refuse_relay((cmd_in_t){origin->req, origin->req_len}, origin->src));
  }
  ERR_CHECK(in.len <= ARGS_MAX, ERR_CMD_BAD_LEN, .got = (uint16_t)in.len, .need = ARGS_MAX);
  uint8_t buf[REQ_HEAD + in.len];  // at most one request
  const sys_device_router_hdr_t hdr = {.dir = dir, .id = where->remote_id, .op = op};
  buf[0] = MODULE_ID_SYS_DEVICE;
  memcpy(buf + 1, &hdr, sizeof(hdr));
  if (in.len > 0) {
    memcpy(buf + REQ_HEAD, in.data, in.len);
  }
  const cmd_in_t req = {buf, REQ_HEAD + in.len};
  const uint8_t board = where->board;
  const bool read = dir == CMD_DIR_READ;
  out->len = 0;
  const bool direct = read && (op_flags & SYS_DEVICE_OP_DIRECT);
  bool wired = false;
  if ((where->flags & SYS_DEVICE_REMOTE_WIRED) != 0u) {
    data_matrix_port_id_t port = 0;
    const err_h route = sys_session_port(board, MODULE_ID_ROUTER, &port);
    if (route != NULL) {
      return down(route, board, where->remote_id);
    }
    wired = wired_now(board);
  }
  if (wired || direct) {
    // Every call waits for its answer: a read's value is of this pass, a write's error comes at once.
    uint8_t answer[ANSWER_MAX];
    uint32_t answer_len = 0;
    const err_h err = read ? sys_session_request_wait(board, req, 0, 0, out->data, out->cap, &out->len)
                           : sys_session_request_wait(board, req, 0, 0, answer, sizeof(answer), &answer_len);
    if (err == NULL && !read) {
      sys_watch_stale(board, req, DEV_TARGET);
    }
    return down(err, board, where->remote_id);
  }
  if (read) {
    return down(sys_watch_read(board, req, out->data, out->cap, &out->len), board, where->remote_id);
  }
  return down(sys_session_request(board, req, 0, 0, on_write_done, (void*)(uintptr_t)board), board, where->remote_id);
}

/* ----------------------------------------------------------------------------
 * The task and init
 * ------------------------------------------------------------------------- */

/**
 * @brief The module's task: takes the items of the queue in turn, frames in (take_in) and frames out (send_out). Frames
 * lost meanwhile are reported after the item: the queue was full, so there is one. The report names no device, so it
 * does not go to a subscriber and never comes back into the queue.
 * @param[in] arg Unused
 */
static void remote_task(void* arg) {
  (void)arg;
  while (1) {
    size_t size = 0;
    uint8_t* item = xRingbufferReceive(sys_device_remote_rb, &size, portMAX_DELAY);
    if (item == NULL) {
      continue;
    }
    if (item[0] == IN) {
      take_in(item, (uint32_t)size);
    } else {
      send_out(item + 1u, (uint32_t)size - 1u);
    }
    vRingbufferReturnItem(sys_device_remote_rb, item);
    const uint32_t lost = stats_counter_take(&s_lost);
    if (lost > 0) {
      err_report(ERR_NEW(ERR_REMOTE_QUEUE_FULL, .dropped = lost));
    }
  }
}

/**
 * @brief Starts the module before app_main: the port, the session and device events it follows, the registry's remote
 * hook and the watches' check. Its task starts with the first subscription (ensure_task).
 */
__attribute__((constructor)) static void remote_start(void) {
  sys_event_listen_boot(SYS_EVENT_FILTER(SESSION_EV_GONE), on_gone, SYS_EVENT_RUN_INLINE);
  sys_event_listen_boot(SYS_EVENT_FILTER(SESSION_EV_REACHED), on_reached, SYS_EVENT_RUN_INLINE);
  err_boot(data_matrix_register(&s_port));
  sys_event_listen_boot(SYS_EVENT_FILTER(SYS_DEVICE_EV_CREATED), on_created, SYS_EVENT_RUN_QUEUED_DEVICE);
  sys_event_listen_boot((sys_event_key_t){.tag = EVT_TAG(MODULE_ID_SYS_DEVICE, SYS_EVENT_ANY_CODE),
                                          .source = SYS_DEVICE_ID_NONE, .channel = SYS_EVENT_ANY_CHANNEL},
                        on_sweep, SYS_EVENT_RUN_QUEUED_DEVICE);
  sys_device_set_remote(call);
  sys_watch_set_check(refuse_relay);
}
