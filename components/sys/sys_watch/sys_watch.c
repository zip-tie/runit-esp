/**
 * @file sys_watch.c
 * @brief The watches this board runs: the table, the period of each read, the entry each answer makes (pushed out
 *        of the WATCH port), the ADD, REMOVE and LIST operations, and the removal of a session's watches when the
 *        session ends.
 */
#include "sys_watch.h"

#include <string.h>

#include "board_timer.h"
#include "crc.h"
#include "data_matrix.h"
#include "kconfig/sys_watch.h"
#include "router_queue.h"
#include "sys_session.h"
#include "sys_session_events.h"
#include "sys_watch_internal.h"
#include "utils.h"

ERR_MODULE_DEFINE(MODULE_ID_WATCH, ERR_SYS_WATCH_MAP)

/* What the last entry sent was (watch_t.last). */
typedef enum sys_watch_last_e : uint8_t {
  LAST_NONE  = 0u,  // nothing yet
  LAST_OK    = 1u,  // an OK answer, `crc` its CRC (ON_CHANGE)
  LAST_ERROR = 2u,  // an error: the next ones are sent like a value that stays, after max_silence
} sys_watch_last_e;

/** @brief One watch: its head, the read it runs, its owner, and the state of its last entry. */
typedef struct {
  bool busy;      // its read is on the router's queue
  sys_watch_last_e last;
  uint8_t owner;
  uint8_t read_len;
  uint8_t gen;    // changes when the slot is taken again: a read of the watch before is dropped
  uint16_t since_read;  // ticks since its last read started
  uint16_t since_sent;  // ticks since its last entry went
  uint32_t crc;
  sys_watch_head_t head;  // id 0: a free slot (ADD never takes 0)
  uint8_t read[SYS_WATCH_READ_MAX];
} watch_t;

/** @brief Whether a watch slot holds a watch (head.id is 0 for a free one) */
#define USED(w) ((w)->head.id != 0u)

/**
 * @brief Guards the watches. Held over a push and a router_inject (neither blocks nor calls back here), never over
 * sys_event.
 */
U_MUTEX_DEFINE(sys_watch_mutex);

/** @brief The watch table and the board timer that ticks it */
static struct {
  watch_t watches[CONFIG_SYS_WATCH_MAX];
  board_timer_t timer;
} s_watch U_PSRAM_BSS;

/** @brief The check of ADD set at boot (sys_watch_set_check); read without a lock afterwards. */
static sys_watch_check_f s_check;

/* ----------------------------------------------------------------------------
 * A read's answer (the task that ran it: the router's, or a lane's): the entry, [hdr PUSH, MODULE_ID_WATCH][owner][id][status][data], out of WATCH
 * to its owner's session and to the raw outputs linked (the raw telemetry, where whoever listens keeps its own by
 * `owner`), NOWAIT. A line that does not take it loses it; max_silence sends the value again.
 * ------------------------------------------------------------------------- */

/**
 * @brief The answer of a watch's read: pushes its entry when it is due, or removes the watch when the answer is
 * too long for an entry.
 * @param[in] ctx The watch's slot and generation (SYS_WATCH_CTX)
 * @param[in] cmd The read command (unused)
 * @param[in] status ROUTER_STATUS_* of the answer
 * @param[in] data The answer, or the error record
 * @param[in] len Its bytes
 * @return NULL; ERR_CMD_OUT_FULL when the answer did not fit an entry (the watch is removed)
 */
static err_h on_read(void* ctx, const cmd_req_t* cmd, router_status_e status, const uint8_t* data, uint32_t len) {
  (void)cmd;
  const bool too_long = SYS_WATCH_ENTRY_HEAD + len > CMD_DATA_MAX;
  bool removed = false;
  watch_t* w = &s_watch.watches[SYS_WATCH_CTX_SLOT(ctx)];
  U_MUTEX_GUARD(sys_watch_mutex);
  if (USED(w) && w->gen == SYS_WATCH_CTX_GEN(ctx) && too_long) {
    w->head.id = 0;  // an answer no entry can carry: the watch removes itself
    w->gen++;
    removed = true;
  } else if (USED(w) && w->gen == SYS_WATCH_CTX_GEN(ctx)) {
    w->busy = false;
    const bool ok = status == ROUTER_STATUS_OK;
    const bool on_change = w->head.trigger == SYS_WATCH_ON_CHANGE;
    const uint32_t crc = (ok && on_change) ? crc32_ieee(0, data, len) : 0u;
    const bool silent = w->head.max_silence != 0u && w->since_sent >= w->head.max_silence;
    const bool changed = w->last != LAST_OK || crc != w->crc;
    const bool send = silent || (ok ? !on_change || changed : w->last != LAST_ERROR);
    if (send) {
      const uint8_t entry_head[SYS_WATCH_ENTRY_HEAD] = {w->owner, w->head.id, status};
      // None: an owner whose session shows no WATCH (the app's on BLE and MQTT), or with no session: the raw outputs only.
      data_matrix_port_id_t to = 0;
      (void)sys_session_find(w->owner, MODULE_ID_WATCH, &to);
      data_matrix_push_to(&sys_watch_port, to, 0, entry_head, sizeof(entry_head), data, len);
      w->last = ok ? LAST_OK : LAST_ERROR;
      w->crc = crc;
      w->since_sent = 0;
    }
  }
  ERR_CHECK(!removed, ERR_CMD_OUT_FULL, .need = (uint16_t)(SYS_WATCH_ENTRY_HEAD + len), .cap = (uint16_t)CMD_DATA_MAX);
  return NULL;
}

/* ----------------------------------------------------------------------------
 * The tick (the board timers' task)
 * ------------------------------------------------------------------------- */

/**
 * @brief The board timer's step: ages every watch and starts the reads that are due (one at a time per watch).
 * @param[in] arg Unused
 */
static void on_tick(void* arg) {
  (void)arg;
  U_MUTEX_GUARD(sys_watch_mutex);
  for (watch_t* w = s_watch.watches; w < s_watch.watches + CONFIG_SYS_WATCH_MAX; w++) {
    if (!USED(w)) {
      continue;
    }
    w->since_read = w->since_read < UINT16_MAX ? (uint16_t)(w->since_read + 1u) : UINT16_MAX;
    w->since_sent = w->since_sent < UINT16_MAX ? (uint16_t)(w->since_sent + 1u) : UINT16_MAX;
    if (w->busy || w->since_read < w->head.period) {
      continue;
    }
    void* ctx = SYS_WATCH_CTX(w - s_watch.watches, w->gen);
    err_h err = router_inject((cmd_in_t){w->read, w->read_len}, 0, on_read, ctx);
    if (err == NULL) {  // a full queue: the next tick tries again
      w->busy = true;
      w->since_read = 0;
    }
    err_free(err);
  }
}

/* ----------------------------------------------------------------------------
 * Add, remove, list
 * ------------------------------------------------------------------------- */

void sys_watch_set_check(sys_watch_check_f fn) {
  s_check = fn;
}

err_h sys_watch_add(const sys_watch_head_t* head, cmd_in_t read, uint8_t owner) {
  ERR_CHECK(head->id != 0 && head->period != 0 && head->trigger <= SYS_WATCH_ON_CHANGE && read.len >= 2u &&
                read.len <= SYS_WATCH_READ_MAX && owner != CMD_SRC_NONE && owner <= CMD_SRC_CLIENT_LAST,
            ERR_BAD_ARG);
  ERR_CHECK(read.data[1] == CMD_DIR_READ, ERR_WATCH_NOT_READ, .id = head->id);
  if (s_check != NULL) {
    ERR_TRY(s_check(read, owner));
  }

  watch_t* at = NULL;
  U_MUTEX_GUARD(sys_watch_mutex);
  for (watch_t* w = s_watch.watches; w < s_watch.watches + CONFIG_SYS_WATCH_MAX; w++) {
    if (USED(w) && w->owner == owner && w->head.id == head->id) {
      at = w;  // ADD with an id it has replaces that watch
      break;
    }
    if (!USED(w) && at == NULL) {
      at = w;
    }
  }
  if (at != NULL) {
    *at = (watch_t){
        .owner = owner,
        .read_len = (uint8_t)read.len,
        .gen = (uint8_t)(at->gen + 1u),
        .since_read = head->period,  // the first read at the next tick
        .head = *head,
    };
    memcpy(at->read, read.data, read.len);
  }
  ERR_CHECK(at != NULL, ERR_FULL, .max = CONFIG_SYS_WATCH_MAX);
  return NULL;
}

/**
 * @brief Removes the watches of an owner, or of every owner, with one id or with every id.
 * @param[in] owner The owner's id, or CMD_SRC_ALL for everyone
 * @param[in] id The watch's id, or 0 for every id
 * @return How many watches were removed
 */
static uint32_t remove_watches(uint8_t owner, uint8_t id) {
  uint32_t removed = 0;
  U_MUTEX_GUARD(sys_watch_mutex);
  for (watch_t* w = s_watch.watches; w < s_watch.watches + CONFIG_SYS_WATCH_MAX; w++) {
    const bool theirs = owner == CMD_SRC_ALL || w->owner == owner;
    if (USED(w) && theirs && (id == 0 || w->head.id == id)) {
      w->head.id = 0;  // free
      w->gen++;
      removed++;
    }
  }
  return removed;
}

err_h sys_watch_remove(uint8_t owner, uint8_t id) {
  ERR_CHECK(id != 0 && owner != CMD_SRC_ALL && remove_watches(owner, id) > 0, ERR_WATCH_NOT_FOUND,
            .id = id);
  return NULL;
}

uint8_t sys_watch_list(sys_watch_info_t* out, uint32_t max) {
  uint8_t n = 0;
  U_MUTEX_GUARD(sys_watch_mutex);
  for (watch_t* w = s_watch.watches; w < s_watch.watches + CONFIG_SYS_WATCH_MAX; w++) {
    if (USED(w)) {
      if (n < max) {
        out[n] = (sys_watch_info_t){.head = w->head, .owner = w->owner, .read_len = w->read_len};
      }
      n++;
    }
  }
  return n;
}

/**
 * @brief A session ended (SESSION_EV_GONE, the peer is the event's source): its watches go with it.
 * @param[in] event The SESSION_EV_GONE event
 * @param[in] ctx Unused
 * @return NULL
 */
static err_h on_gone(const sys_event_t* event, void* ctx) {
  (void)ctx;
  (void)remove_watches((uint8_t)event->key.source, 0);
  return NULL;
}

/** @brief Runs before app_main: starts the tick of the watches this board runs, and subscribes to the sessions' end. */
__attribute__((constructor)) static void watch_start(void) {
  board_timer_init(&s_watch.timer, on_tick, NULL);
  board_timer_start(&s_watch.timer, SYS_WATCH_TICK_MS);
  sys_event_listen_boot(SYS_EVENT_FILTER(SESSION_EV_GONE), on_gone, SYS_EVENT_RUN_INLINE);
}
