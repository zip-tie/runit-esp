/**
 * @file sys_watch_client.c
 * @brief Client-side cached remote reads (sys_watch.h "Cached reads"): subscribes to remote watches, receives incoming
 * PUSH entries on sys_watch_port, invalidates on writes and expires idle slots.
 */

#include <string.h>

#include "board_id.h"
#include "board_time.h"
#include "board_timer.h"
#include "data_matrix.h"
#include "err_record.h"
#include "kconfig/sys_watch.h"
#include "router_queue.h"
#include "sys_session.h"
#include "sys_session_events.h"
#include "sys_watch.h"
#include "sys_watch_internal.h"
#include "sys_watch_router.h"
#include "utils.h"

/** @brief Client-side watch polling, idle sweep and staleness thresholds. */
#define IDLE_TICK_MS  100u                                                      /**< Idle-cleanup timer period (ms) */
#define PERIOD_MS     ((uint32_t)CONFIG_SYS_WATCH_READ_PERIOD_MS)               /**< Remote watch period (ms) */
#define PERIOD_TICKS  ((PERIOD_MS + SYS_WATCH_TICK_MS - 1u) / SYS_WATCH_TICK_MS) /**< Remote watch period in watch ticks */
#define MAX_AGE_MS    (3u * PERIOD_MS)                                          /**< Age past which a cached entry is stale */

_Static_assert(2u * PERIOD_TICKS <= UINT16_MAX, "CONFIG_SYS_WATCH_READ_PERIOD_MS in a watch's ticks");

/** @brief Lifecycle state of a cached-read slot. */
typedef enum sys_watch_slot_state_e : uint8_t {
  SLOT_FREE = 0,  /**< Slot unused */
  SLOT_ADDING,    /**< ADD is in flight or retried: incoming entries are ignored */
  SLOT_ACTIVE,    /**< ADD answered OK: incoming entries for this watch are accepted */
} sys_watch_slot_state_e;

/** @brief Cached read state: watch `index + 1` on `board`. */
typedef struct {
  sys_watch_slot_state_e state;
  bool have;                         /**< An entry is kept; while ADDING it is a value from before a write
                                          (sys_watch_stale) */
  bool asked;                        /**< An ADD went out since the peer was last gone: its board may have the watch */
  router_status_e status;            /**< The entry's */
  uint8_t board;                     /**< Remote board ID */
  uint8_t req_len;                   /**< Length of the watched read command */
  uint8_t gen;                       /**< Generation counter: drops stale ADD replies */
  uint16_t len;                      /**< Entry length in bytes (> SYS_WATCH_COPY_MAX yields ERR_CMD_OUT_FULL) */
  uint32_t entry_ms;                 /**< Timestamp of last entry, or of ADD's OK with none kept */
  uint32_t read_ms;                  /**< Timestamp of last sys_watch_read() call */
  uint32_t add_ms;                   /**< Timestamp of last ADD request sent */
  uint8_t req[SYS_WATCH_READ_MAX];   /**< Read command bytes */
  uint8_t data[SYS_WATCH_COPY_MAX];  /**< Cached OK payload or error record */
} slot_t;

/** @brief Mutex protecting s_cl.slots (never held across a session/matrix send). */
U_MUTEX_DEFINE(sys_watch_client_mutex);

/** @brief Client-side watch cache and idle cleanup timer in PSRAM BSS. */
static struct {
  slot_t slots[CONFIG_SYS_WATCH_CLIENT_MAX];  /**< Cached-read slots */
  board_timer_t timer;                        /**< Periodic idle-cleanup timer */
} s_cl U_PSRAM_BSS;

/** @brief Iterates over all client cached-read slots. */
#define FOR_EACH_SLOT(s) for (slot_t* s = s_cl.slots; s < s_cl.slots + CONFIG_SYS_WATCH_CLIENT_MAX; s++)

/**
 * @brief Current uptime in milliseconds.
 * @return Uptime in ms.
 */
static uint32_t now_ms(void) {
  return (uint32_t)board_time_uptime_ms();
}

/* ----------------------------------------------------------------------------
 * ADD: its OK opens the slot for the watch's entries
 * ------------------------------------------------------------------------- */

/**
 * @brief Callback for WATCH ADD replies: transitions matching SLOT_ADDING slots to SLOT_ACTIVE on ROUTER_STATUS_OK.
 * @param[in] ctx    Packed slot index and generation (SYS_WATCH_CTX).
 * @param[in] cmd    Unused.
 * @param[in] status Reply router status.
 * @param[in] data   Unused.
 * @param[in] len    Unused.
 * @return NULL.
 */
static err_h on_added(void* ctx, const cmd_req_t* cmd, router_status_e status, const uint8_t* data, uint32_t len) {
  (void)cmd;
  (void)data;
  (void)len;
  slot_t* s = &s_cl.slots[SYS_WATCH_CTX_SLOT(ctx)];
  U_MUTEX_GUARD(sys_watch_client_mutex);
  if (s->state == SLOT_ADDING && s->gen == SYS_WATCH_CTX_GEN(ctx) && status == ROUTER_STATUS_OK) {
    s->state = SLOT_ACTIVE;
    if (!s->have || now_ms() - s->entry_ms > MAX_AGE_MS) {
      s->have = false;
      s->entry_ms = now_ms();  // no entry within MAX_AGE_MS of it: the entries do not reach this board, ADD again
    }
  }
  return NULL;
}

/**
 * @brief Sends an asynchronous WATCH ADD request to `board`; failed or unacknowledged requests are retried on later
 * reads.
 * @param[in] slot Slot index (watch ID is `slot + 1`).
 * @param[in] gen  Current slot generation.
 * @param[in] board Remote board ID.
 * @param[in] read Read command to watch.
 */
static void send_add(uint8_t slot, uint8_t gen, uint8_t board, cmd_in_t read) {
  const cmd_in_t head = CMD_REQUEST_WRITE(WATCH, OP_ADD, .id = (uint8_t)(slot + 1u), .trigger = SYS_WATCH_ON_CHANGE,
                                          .period = (uint16_t)PERIOD_TICKS,
                                          .max_silence = (uint16_t)(2u * PERIOD_TICKS));
  uint8_t req[CMD_REQUEST_HEAD + sizeof(WATCH_value_OP_ADD_t) + SYS_WATCH_READ_MAX];
  memcpy(req, head.data, head.len);
  memcpy(req + head.len, read.data, read.len);
  err_free(sys_session_request(board, (cmd_in_t){req, head.len + read.len}, 0, 0, on_added,
                               SYS_WATCH_CTX(slot, gen)));
}

/* ----------------------------------------------------------------------------
 * Entries in (the driver's RX task), peers gone, reads not read any more
 * ------------------------------------------------------------------------- */

/**
 * @brief Data-matrix input handler for sys_watch_port. An entry for this board is either of its own cached reads (ids
 * up to CONFIG_SYS_WATCH_CLIENT_MAX), stored in the matching active slot, or of a watch a client added through this
 * board (the ids above), passed on to the other linked ports. One for another owner (a peer's raw output carries them)
 * is dropped.
 * @param[in] self   Module watch port.
 * @param[in] from   Source port ID.
 * @param[in] flags  Frame flags.
 * @param[in] head   Raw watch PUSH packet (`[hdr][owner][id][status][data]`).
 * @param[in] body   Empty: what comes in is in one part.
 */
static void on_entry(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                     cmd_in_t body) {
  cmd_hdr_t hdr;
  if (head.len < CMD_HEAD + SYS_WATCH_ENTRY_HEAD) {
    return;
  }
  memcpy(&hdr, head.data, CMD_HEAD);
  const uint8_t src = hdr.src;
  const uint8_t* data = head.data + CMD_HEAD;
  const uint32_t len = head.len - CMD_HEAD;
  if (data[0] != board_id() || data[1] == 0u) {
    return;  // another owner's entry, or no watch at all
  }
  if (data[1] > CONFIG_SYS_WATCH_CLIENT_MAX) {
    data_matrix_send_except(self, from, flags, head, body);
    return;
  }
  slot_t* s = &s_cl.slots[data[1] - 1u];
  const router_status_e status = data[2];
  const uint32_t n = len - SYS_WATCH_ENTRY_HEAD;
  U_MUTEX_GUARD(sys_watch_client_mutex);
  if (s->state == SLOT_ACTIVE && s->board == src) {  // only after ADD's OK
    s->have = true;
    s->status = status;
    s->len = (uint16_t)n;
    s->entry_ms = now_ms();
    memcpy(s->data, data + SYS_WATCH_ENTRY_HEAD, n < SYS_WATCH_COPY_MAX ? n : SYS_WATCH_COPY_MAX);
  }
}

data_matrix_port_t sys_watch_port = {.id = DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_WATCH), .in = on_entry};

/**
 * @brief Event callback for SESSION_EV_GONE: marks cached slots for the disconnected peer as SLOT_ADDING so the next
 * read re-adds their watches.
 * @param[in] event Session event.
 * @param[in] ctx   Unused.
 * @return NULL.
 */
static err_h on_gone(const sys_event_t* event, void* ctx) {
  (void)ctx;
  const uint8_t peer = (uint8_t)event->key.source;
  U_MUTEX_GUARD(sys_watch_client_mutex);
  FOR_EACH_SLOT(s) {
    if (s->state != SLOT_FREE && (peer == CMD_SRC_ALL || s->board == peer)) {
      s->state = SLOT_ADDING;
      s->have = false;
      s->asked = false;  // the watches of this board went with the session
      s->gen++;
      s->add_ms = now_ms() - PERIOD_MS;
    }
  }
  return NULL;
}

/**
 * @brief Idle-timer callback: frees cached slots unread for CONFIG_SYS_WATCH_IDLE_MS and sends WATCH REMOVE to their
 * remote boards.
 * @param[in] arg Unused.
 */
static void on_idle_tick(void* arg) {
  (void)arg;
  FOR_EACH_SLOT(s) {
    bool send_remove;
    uint8_t board;
    {
      U_MUTEX_GUARD(sys_watch_client_mutex);
      const bool idle = s->state != SLOT_FREE && now_ms() - s->read_ms > CONFIG_SYS_WATCH_IDLE_MS;
      send_remove = idle && s->asked;
      board = s->board;
      if (idle) {
        s->state = SLOT_FREE;
        s->gen++;
      }
    }
    if (send_remove) {
      const cmd_in_t req = CMD_REQUEST_WRITE(WATCH, OP_REMOVE, .id = (uint8_t)(s - s_cl.slots + 1));
      err_free(sys_session_request(board, req, 0, 0, NULL, NULL));
    }
  }
}

/* ----------------------------------------------------------------------------
 * Read and stale
 * ------------------------------------------------------------------------- */

err_h sys_watch_read(uint8_t board, cmd_in_t read, void* buf, uint32_t cap, uint32_t* len) {
  ERR_CHECK(cmd_src_is_board(board) && board != board_id() && read.len >= 2u && read.len <= SYS_WATCH_READ_MAX,
            ERR_BAD_ARG);
  ERR_CHECK(read.data[1] == CMD_DIR_READ, ERR_WATCH_NOT_READ, .id = 0);

  const uint32_t now = now_ms();
  slot_t* at = NULL;
  bool add = false;
  uint8_t gen = 0;
  err_h err = NULL;
  {
    U_MUTEX_GUARD(sys_watch_client_mutex);
    FOR_EACH_SLOT(s) {
      const bool same = s->board == board && s->req_len == read.len && memcmp(s->req, read.data, read.len) == 0;
      if (s->state != SLOT_FREE && same) {
        at = s;
        break;
      }
      if (s->state == SLOT_FREE && at == NULL) {
        at = s;
      }
    }
    if (at != NULL) {
      if (at->state == SLOT_FREE) {
        *at = (slot_t){.state = SLOT_ADDING,
                       .board = board,
                       .req_len = (uint8_t)read.len,
                       .gen = (uint8_t)(at->gen + 1u),
                       .add_ms = now - PERIOD_MS};
        memcpy(at->req, read.data, read.len);
      }
      at->read_ms = now;
      // An ACTIVE slot with nothing as new as MAX_AGE_MS (no entry since ADD's OK, or the last too old): the watch is
      // gone on its board, or its entries do not reach this one. It is added again; this read says what it held.
      const uint32_t age = now - at->entry_ms;
      const bool old = age > MAX_AGE_MS;
      if (old && at->state == SLOT_ACTIVE) {
        const uint16_t shown = (uint16_t)(age > UINT16_MAX ? UINT16_MAX : age);
        err = at->have ? ERR_NEW(ERR_WATCH_STALE, .board = board, .age_ms = shown)
                       : ERR_NEW(ERR_WATCH_NO_VALUE, .board = board);
        at->state = SLOT_ADDING;
        at->have = false;
        at->gen++;
        at->add_ms = now - PERIOD_MS;
      } else if (!at->have || old) {
        err = ERR_NEW(ERR_WATCH_NO_VALUE, .board = board);
      } else if (at->status != ROUTER_STATUS_OK) {  // that board's chain under ERR_REMOTE
        err = router_remote_chain(at->data, at->len < SYS_WATCH_COPY_MAX ? at->len : SYS_WATCH_COPY_MAX, board, 0);
      } else if (at->len > SYS_WATCH_COPY_MAX) {
        err = ERR_NEW(ERR_CMD_OUT_FULL, .need = at->len, .cap = (uint16_t)SYS_WATCH_COPY_MAX);
      } else if (at->len > cap) {
        *len = at->len;
        err = ERR_NEW(ERR_CMD_BAD_LEN, .got = at->len, .need = (uint16_t)cap);
      } else {
        *len = at->len;
        memcpy(buf, at->data, at->len);
      }
      add = at->state == SLOT_ADDING && now - at->add_ms >= PERIOD_MS;
      if (add) {
        at->asked = true;
        at->add_ms = now;
      }
      gen = at->gen;
    }
  }
  ERR_CHECK(at != NULL, ERR_FULL, .max = CONFIG_SYS_WATCH_CLIENT_MAX);
  if (add) {
    send_add((uint8_t)(at - s_cl.slots), gen, board, read);
  }
  return err;
}

/* A write went to `board`: what its cached reads hold is from before it. Their watches are added again: ADD's OK
 * comes after the write's answer, so every entry taken from then on was read after the write, and the watch sends its
 * first read at once. Until then a read still gets the value held, for as long as it is not too old: a program that
 * writes and reads all the time would else never have one. An error held is dropped: the write may have ended it. */
void sys_watch_stale(uint8_t board, cmd_in_t write, uint32_t target_len) {
  if (write.len < 2u + target_len) {
    return;
  }
  FOR_EACH_SLOT(s) {
    uint8_t req[SYS_WATCH_READ_MAX];
    bool hit;
    uint8_t gen;
    uint8_t req_len;
    {
      U_MUTEX_GUARD(sys_watch_client_mutex);
      hit = s->state == SLOT_ACTIVE && s->board == board && s->req[0] == write.data[0] &&
            s->req_len >= 2u + target_len && memcmp(s->req + 2u, write.data + 2u, target_len) == 0;
      if (hit) {
        s->state = SLOT_ADDING;
        s->have = s->have && s->status == ROUTER_STATUS_OK;
        s->gen++;
        s->add_ms = now_ms();
        memcpy(req, s->req, s->req_len);
      }
      gen = s->gen;
      req_len = s->req_len;
    }
    if (hit) {
      send_add((uint8_t)(s - s_cl.slots), gen, board, (cmd_in_t){req, req_len});
    }
  }
}

/** @brief Constructor: starts the idle cleanup timer, subscribes to SESSION_EV_GONE and registers sys_watch_port. */
__attribute__((constructor)) static void client_start(void) {
  board_timer_init(&s_cl.timer, on_idle_tick, NULL);
  board_timer_start(&s_cl.timer, IDLE_TICK_MS);
  sys_event_listen_boot(SYS_EVENT_FILTER(SESSION_EV_GONE), on_gone, SYS_EVENT_RUN_INLINE);
  err_boot(data_matrix_register(&sys_watch_port));
}
