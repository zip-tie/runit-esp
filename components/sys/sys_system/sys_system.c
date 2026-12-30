/**
 * @file sys_system.c
 * @brief System state, safe-state transitions, dead-man handling, time broadcast and delayed restart (sys_system.h).
 */

#include "sys_system.h"

#include <string.h>

#include "board_time.h"
#include "board_timer.h"
#include "err_record.h"
#include "esp_log.h"
#include "esp_system.h"
#include "kconfig/sys_system.h"
#include "router_queue.h"
#include "sys_device.h"
#include "sys_event.h"
#include "sys_session.h"
#include "sys_session_events.h"
#include "sys_system_events.h"
#include "sys_system_router.h"
#include "utils.h"

/** @brief Log tag for system state changes. */
#define TAG __FILE_NAME__

/** @brief Delay before esp_restart() so the RESTART command reply can leave first. */
#define RESTART_DELAY_MS 100u

/** @brief How often a device the safe state's sweep left at work (its lock was not free) is tried again. */
#define FINISH_MS 20u

/** @brief Room for a device per reason: sys_system_safe_reason_e counts from 1. */
#define REASONS (SYS_SYSTEM_SAFE_FAULT + 1u)

/** @brief Serializes the sweeps into and out of the safe state; taken by router tasks only, before any device's lock. */
U_MUTEX_DEFINE(sys_safe_mutex);
/** @brief Guards the safe state's fields of s_sys and the changes of the latch; held for a few instructions. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/** @brief System runtime state: the safe state and the timers. */
static struct {
  board_timer_t time_timer;      /**< Periodic timer: a clock a client gave goes on every open board session */
  board_timer_t restart_timer;   /**< One-shot timer for delayed RESTART */
  board_timer_t finish_timer;    /**< One-shot timer: the devices the sweep left at work are tried again */
  bool time_given;               /**< A client or this board itself set the clock, no other board: it is sent on (atomic) */
  /* The safe state, under s_lock. The latch itself is the registry's (sys_device_safe_set), changed under s_lock too. */
  sys_system_safe_reason_e safe_reason;  /**< Of the last entry, or 0 */
  TickType_t safe_since;                 /**< Tick of the last entry */
  bool sweep_due;                        /**< An entry whose sweep has not started yet: the safe state can't be left
                                              before it */
  bool finish_due;                       /**< finish_timer fired: on_urgent tries the devices left at work */
  uint32_t pending;                      /**< Bit per sys_system_safe_reason_e requested and not taken by on_urgent
                                              yet */
  uint8_t pending_device[REASONS];       /**< The device of each pending reason */
} s_sys;

/* ----------------------------------------------------------------------------
 * Safe state: latched at once by whoever finds the reason (note), then SAFE to its listeners (the VM stops) and every
 * device suspended, on a router task. The latch refuses what would start an output from its first moment on, so a late
 * sweep only ends what works already.
 * ------------------------------------------------------------------------- */

static void on_urgent(void);

/**
 * @brief Latches the safe state and notes why. A request made while the board is in it asks for no new sweep: a device
 * whose suspend fails with a critical error would ask for ever.
 * @param[in] reason  Why
 * @param[in] device  The device whose error caused it, or SYS_DEVICE_ID_NONE
 * @param[in] request true: on_urgent does the rest; false: the caller does
 */
static void note(sys_system_safe_reason_e reason, uint8_t device, bool request) {
  U_CRITICAL_GUARD(&s_lock);
  s_sys.sweep_due = s_sys.sweep_due || !request || !sys_device_safe();
  s_sys.safe_since = xTaskGetTickCount();
  s_sys.safe_reason = reason;
  if (request) {
    s_sys.pending |= 1u << reason;
    s_sys.pending_device[reason] = device;
  }
  sys_device_safe_set(true);
}

/** @brief Tries the devices still at work again in FINISH_MS, when there are any. */
static void finish_later(void) {
  if (!sys_device_all_suspended()) {
    board_timer_once(&s_sys.finish_timer, FINISH_MS);
  }
}

/**
 * @brief Suspends every device and has the ones that were busy tried again until none is left at work.
 * @return The sweep's first error
 */
static err_h suspend_all(void) {
  U_MUTEX_GUARD(sys_safe_mutex);
  {
    U_CRITICAL_GUARD(&s_lock);
    s_sys.sweep_due = false;
  }
  const err_h err = sys_device_sweep(CONTRACT_SYS_DEVICE_OP_SUSPEND);
  finish_later();
  return err;
}

/**
 * @brief Tells the listeners of an entry: inline, before the devices are suspended.
 * @param[in] reason Why
 * @param[in] device The device that caused it, or SYS_DEVICE_ID_NONE
 * @return The publish's error
 */
static err_h publish_safe(sys_system_safe_reason_e reason, uint8_t device) {
  ESP_LOGW(TAG, "safe state (reason %d, device %u)", (int)reason, (unsigned)device);
  return SYS_EVENT_PUBLISH(SYS_EV_SAFE, device, (uint16_t)reason);
}

err_h sys_system_enter_safe_state(sys_system_safe_reason_e reason, uint8_t device) {
  note(reason, device, false);
  err_h err = publish_safe(reason, device);
  ERR_KEEP_FIRST(err, suspend_all());
  return err;
}

void sys_system_request_safe_state(sys_system_safe_reason_e reason, uint8_t device) {
  note(reason, device, true);
  err_report(router_run_urgent(on_urgent));
}

/** @brief Urgent-task callback: does what the requests and the finish timer left to do. */
static void on_urgent(void) {
  uint8_t device[REASONS];
  uint32_t pending = 0u;
  bool finish = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    pending = s_sys.pending;
    memcpy(device, s_sys.pending_device, sizeof(device));
    finish = s_sys.finish_due;
    s_sys.finish_due = false;
  }

  for (uint32_t reason = SYS_SYSTEM_SAFE_STOP; reason < REASONS; reason++) {
    if (pending & (1u << reason)) {
      err_report(publish_safe((sys_system_safe_reason_e)reason, device[reason]));
    }
  }
  bool sweep = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    s_sys.pending &= ~pending;  // only now: until its listeners were told, an entry can't be left
    sweep = s_sys.sweep_due;
  }
  if (sweep) {
    err_report(suspend_all());
  } else if (finish) {
    U_MUTEX_GUARD(sys_safe_mutex);
    sys_device_safe_finish();
    finish_later();
  }
}

/**
 * @brief One-shot timer callback: the devices left at work are tried again on the urgent task.
 * @param[in] arg Unused.
 */
static void on_finish(void* arg) {
  (void)arg;
  if (!sys_device_safe()) {
    return;
  }
  {
    U_CRITICAL_GUARD(&s_lock);
    s_sys.finish_due = true;
  }
  err_report(router_run_urgent(on_urgent));
}

/**
 * @brief Lets the latch go and resumes every device; latched again, with every device suspended, when one fails.
 * @param[out] reason The reason the board was in it, 0: it was not
 * @return NULL when every device works; ERR_DEV_SAFE_STATE when the board enters the safe state meanwhile
 */
static err_h resume_all(sys_system_safe_reason_e* reason) {
  U_MUTEX_GUARD(sys_safe_mutex);
  bool entering = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    entering = s_sys.sweep_due || s_sys.pending != 0u;
    if (!entering) {
      sys_device_safe_set(false);
    }
    *reason = s_sys.safe_reason;
  }
  ERR_CHECK(!entering, ERR_DEV_SAFE_STATE, .id = SYS_DEVICE_ID_NONE);

  err_h err = sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESUME);
  bool again = false;
  {
    U_CRITICAL_GUARD(&s_lock);
    again = sys_device_safe();  // an entry came while the devices resumed: its sweep waits for the mutex
    if (!again && err == NULL) {
      s_sys.safe_reason = 0;
    } else if (!again && *reason != 0) {
      sys_device_safe_set(true);
    }
  }
  if (err != NULL && !again && *reason != 0) {  // all or nothing: the ones that resumed go back
    sys_device_safe_finish();
    finish_later();
  }
  if (err == NULL && again) {
    err = ERR_NEW(ERR_DEV_SAFE_STATE, .id = SYS_DEVICE_ID_NONE);
  }
  return err;
}

err_h sys_system_leave_safe_state(void) {
  sys_system_safe_reason_e reason = 0;
  ERR_TRY(resume_all(&reason));
  return reason != 0 ? SYS_EVENT_PUBLISH(SYS_EV_SAFE_LEFT, SYS_DEVICE_ID_NONE, reason) : NULL;
}

void sys_system_safe_state_get(sys_system_safe_reason_e* reason, uint32_t* for_ms) {
  TickType_t since = 0;
  {
    U_CRITICAL_GUARD(&s_lock);
    since = s_sys.safe_since;
    *reason = s_sys.safe_reason;
  }
  *for_ms = *reason == 0 ? 0u : (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount() - since);
}

/* ----------------------------------------------------------------------------
 * The start
 * ------------------------------------------------------------------------- */

/** @brief The answer of the command behind the boot's records: they have run. */
static err_h on_records_ran(void* ctx, const cmd_req_t* cmd, router_status_e status, const uint8_t* data,
                            uint32_t len) {
  (void)ctx, (void)cmd, (void)status, (void)data, (void)len;
  return SYS_EVENT_PUBLISH(SYS_EV_STARTED, SYS_DEVICE_ID_NONE, 0);
}

err_h sys_system_tell_started(void) {
  return router_inject(CMD_REQUEST_READ(SYS, OP_PING), 0, on_records_ran, NULL);  // the queue runs in order
}

/* ----------------------------------------------------------------------------
 * Dead-man: the end of a session that has it on (sys_session.md "The dead-man") requests the safe state.
 * ------------------------------------------------------------------------- */

/**
 * @brief Broadcasts a fire-and-forget command to every open board session except `except`.
 * @param[in] req    The command (CMD_REQUEST_WRITE).
 * @param[in] flags  Router flags (e.g., ROUTER_FLAG_URGENT).
 * @param[in] except Peer source ID to skip, or CMD_SRC_NONE.
 */
static void broadcast(cmd_in_t req, router_flag_e flags, uint8_t except) {
  err_report(sys_session_broadcast_except(req, flags, except));
}

/**
 * @brief Event callback for SESSION_EV_GONE: requests the safe state and broadcasts urgent STOP when a safety session ends.
 * @param[in] event Session event.
 * @param[in] ctx   Unused.
 * @return NULL.
 */
static err_h on_gone(const sys_event_t* event, void* ctx) {
  (void)ctx;
  if (SYS_EVENT_DATA(event, SESSION_EV_GONE)->safety != 0u) {
    sys_system_request_safe_state(SYS_SYSTEM_SAFE_DEADMAN, SYS_DEVICE_ID_NONE);
    broadcast(CMD_REQUEST_WRITE(SYS, OP_STOP), ROUTER_FLAG_URGENT, CMD_SRC_NONE);
  }
  return NULL;
}

/* ----------------------------------------------------------------------------
 * The clock: one board, the one a client set last, gives it to the others
 * ------------------------------------------------------------------------- */

/**
 * @brief Sends this board's clock on every open board session except `except`. Nothing while it was never set.
 * @param[in] except Peer source ID to skip, or CMD_SRC_NONE.
 */
static void send_time(uint8_t except) {
  const uint64_t unix_ms = board_time_unix_ms();
  if (unix_ms == 0) {
    return;
  }
  broadcast(CMD_REQUEST_WRITE(SYS, OP_TIME, .unix_ms = unix_ms), 0, except);
}

err_h sys_system_time_set(uint64_t unix_ms, uint8_t from) {
  const bool first = !board_time_is_set();
  ERR_CHECK(board_time_set(unix_ms), ERR_BAD_ARG);
  const bool given = from > CMD_SRC_BOARD_LAST;  // CMD_SRC_NONE may be a board no id was given to
  __atomic_store_n(&s_sys.time_given, given, __ATOMIC_RELAXED);
  if (given || first) {
    send_time(from);
  }
  return NULL;
}

/** @brief Whether this board gives its clock to the others. */
static bool gives_time(void) {
  return __atomic_load_n(&s_sys.time_given, __ATOMIC_RELAXED);
}

/**
 * @brief The clock of a board that was asked for it (on_reached): taken when it has one and this board still has none.
 * @param[in] ctx    The board.
 * @param[in] cmd    Unused.
 * @param[in] status router_status_e.
 * @param[in] data   The answer, or the error record.
 * @param[in] len    Its bytes.
 * @return NULL; else the call's error, or the clock's.
 */
static err_h on_time_answer(void* ctx, const cmd_req_t* cmd, router_status_e status, const uint8_t* data,
                            uint32_t len) {
  (void)cmd;
  if (status != ROUTER_STATUS_OK) {
    err_h chain = NULL;
    err_free(err_record_parse(data, len, &chain));
    return chain;
  }
  sys_system_time_t answer;
  ERR_CHECK(len == sizeof(answer), ERR_BAD_ARG);
  memcpy(&answer, data, sizeof(answer));
  if (answer.unix_ms == 0 || board_time_is_set()) {
    return NULL;
  }
  return sys_system_time_set(answer.unix_ms, (uint8_t)(uintptr_t)ctx);
}

/**
 * @brief Periodic timer callback: a board that gives its clock sends it to open board sessions.
 * @param[in] arg Unused.
 */
static void on_time_tick(void* arg) {
  (void)arg;
  if (gives_time()) {
    send_time(CMD_SRC_NONE);
  }
}

/**
 * @brief Event callback for SESSION_EV_REACHED of a board: a board that gives its clock sends it, one that has none
 * asks the board it reached.
 * @param[in] event Session event.
 * @param[in] ctx   Unused.
 * @return NULL, or the error of a question that could not go out.
 */
static err_h on_reached(const sys_event_t* event, void* ctx) {
  (void)ctx;
  const uint8_t peer = (uint8_t)event->key.source;
  if (!cmd_src_is_board(peer)) {
    return NULL;
  }
  if (gives_time()) {
    send_time(CMD_SRC_NONE);
  } else if (!board_time_is_set()) {
    return sys_session_request(peer, CMD_REQUEST_READ(SYS, OP_TIME), 0, 0, on_time_answer, (void*)(uintptr_t)peer);
  }
  return NULL;
}

/* ----------------------------------------------------------------------------
 * Restart, init
 * ------------------------------------------------------------------------- */

/**
 * @brief One-shot timer callback: restarts the chip via esp_restart().
 * @param[in] arg Unused.
 */
static void restart_now(void* arg) {
  (void)arg;
  esp_restart();
}

void sys_system_restart_later(void) {
  board_timer_once(&s_sys.restart_timer, RESTART_DELAY_MS);
}

/** @brief Constructor: subscribes to session events and sets up the timers and starts the time broadcast before app_main. */
__attribute__((constructor)) static void system_start(void) {
  sys_event_listen_boot(SYS_EVENT_FILTER(SESSION_EV_GONE), on_gone, SYS_EVENT_RUN_INLINE);
  sys_event_listen_boot(SYS_EVENT_FILTER(SESSION_EV_REACHED), on_reached, SYS_EVENT_RUN_INLINE);
  board_timer_init(&s_sys.restart_timer, restart_now, NULL);
  board_timer_init(&s_sys.finish_timer, on_finish, NULL);
  board_timer_init(&s_sys.time_timer, on_time_tick, NULL);
  board_timer_start(&s_sys.time_timer, CONFIG_SYS_SYSTEM_TIME_PERIOD_S * 1000u);
}
