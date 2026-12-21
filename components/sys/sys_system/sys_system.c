/**
 * @file sys_system.c
 * @brief System state, safe-state transitions, dead-man handling, time broadcast and delayed restart (sys_system.h).
 */

#include "sys_system.h"

#include <string.h>

#include "board_time.h"
#include "board_timer.h"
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

/** @brief Log tag for system state changes. */
#define TAG __FILE_NAME__

/** @brief Delay before esp_restart() so the RESTART command reply can leave first. */
#define RESTART_DELAY_MS 100u

/** @brief How often a device the safe state's sweep left at work (its lock was not free) is tried again. */
#define FINISH_MS 20u

/** @brief Room for a device per reason: sys_safe_reason_e counts from 1. */
#define REASONS (SYS_SAFE_FAULT + 1u)

/** @brief Serializes the sweeps into and out of the safe state; taken by router tasks only, before any device's lock. */
U_MUTEX_DEFINE(sys_safe_mutex);
/** @brief Guards the safe state's fields of s_sys and the changes of the latch; held for a few instructions. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/** @brief System runtime state: the safe state and the timers. */
static struct {
  board_timer_t time_timer;      /**< Periodic timer broadcasting this board's clock on open board sessions */
  board_timer_t restart_timer;   /**< One-shot timer for delayed RESTART */
  board_timer_t finish_timer;    /**< One-shot timer: the devices the sweep left at work are tried again */
  /* The safe state, under s_lock. The latch itself is the registry's (sys_device_safe_set), changed under s_lock too. */
  uint8_t safe_reason;           /**< sys_safe_reason_e of the last entry, or 0 */
  TickType_t safe_since;         /**< Tick of the last entry */
  bool sweep_due;                /**< An entry whose sweep has not started yet: the safe state can't be left before it */
  bool finish_due;               /**< finish_timer fired: on_urgent tries the devices left at work */
  uint32_t pending;              /**< Bit per sys_safe_reason_e requested and not taken by on_urgent yet */
  uint8_t pending_device[REASONS]; /**< The device of each pending reason */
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
static void note(sys_safe_reason_e reason, uint8_t device, bool request) {
  portENTER_CRITICAL(&s_lock);
  s_sys.sweep_due = s_sys.sweep_due || !request || !sys_device_safe();
  s_sys.safe_since = xTaskGetTickCount();
  s_sys.safe_reason = (uint8_t)reason;
  if (request) {
    s_sys.pending |= 1u << reason;
    s_sys.pending_device[reason] = device;
  }
  sys_device_safe_set(true);
  portEXIT_CRITICAL(&s_lock);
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
  portENTER_CRITICAL(&s_lock);
  s_sys.sweep_due = false;
  portEXIT_CRITICAL(&s_lock);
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
static err_h publish_safe(sys_safe_reason_e reason, uint8_t device) {
  ESP_LOGW(TAG, "safe state (reason %d, device %u)", (int)reason, (unsigned)device);
  return SYS_EVENT_PUBLISH(SYS_EV_SAFE, device, (uint16_t)reason);
}

err_h sys_system_enter_safe_state(sys_safe_reason_e reason, uint8_t device) {
  note(reason, device, false);
  err_h err = publish_safe(reason, device);
  ERR_KEEP_FIRST(err, suspend_all());
  return err;
}

void sys_system_request_safe_state(sys_safe_reason_e reason, uint8_t device) {
  note(reason, device, true);
  err_report(router_run_urgent(on_urgent));
}

/** @brief Urgent-task callback: does what the requests and the finish timer left to do. */
static void on_urgent(void) {
  uint8_t device[REASONS];
  portENTER_CRITICAL(&s_lock);
  const uint32_t pending = s_sys.pending;
  memcpy(device, s_sys.pending_device, sizeof(device));
  const bool finish = s_sys.finish_due;
  s_sys.finish_due = false;
  portEXIT_CRITICAL(&s_lock);

  for (uint32_t reason = SYS_SAFE_STOP; reason < REASONS; reason++) {
    if (pending & (1u << reason)) {
      err_report(publish_safe((sys_safe_reason_e)reason, device[reason]));
    }
  }
  portENTER_CRITICAL(&s_lock);
  s_sys.pending &= ~pending;  // only now: until its listeners were told, an entry can't be left
  const bool sweep = s_sys.sweep_due;
  portEXIT_CRITICAL(&s_lock);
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
  portENTER_CRITICAL(&s_lock);
  s_sys.finish_due = true;
  portEXIT_CRITICAL(&s_lock);
  err_report(router_run_urgent(on_urgent));
}

/**
 * @brief Lets the latch go and resumes every device; latched again, with every device suspended, when one fails.
 * @param[out] reason The reason the board was in it, 0: it was not
 * @return NULL when every device works; ERR_DEV_SAFE_STATE when the board enters the safe state meanwhile
 */
static err_h resume_all(uint8_t* reason) {
  U_MUTEX_GUARD(sys_safe_mutex);
  portENTER_CRITICAL(&s_lock);
  const bool entering = s_sys.sweep_due || s_sys.pending != 0u;
  if (!entering) {
    sys_device_safe_set(false);
  }
  *reason = s_sys.safe_reason;
  portEXIT_CRITICAL(&s_lock);
  ERR_CHECK(!entering, ERR_DEV_SAFE_STATE, .id = SYS_DEVICE_ID_NONE);

  err_h err = sys_device_sweep(CONTRACT_SYS_DEVICE_OP_RESUME);
  portENTER_CRITICAL(&s_lock);
  const bool again = sys_device_safe();  // an entry came while the devices resumed: its sweep waits for the mutex
  if (!again && err == NULL) {
    s_sys.safe_reason = 0;
  } else if (!again && *reason != 0) {
    sys_device_safe_set(true);
  }
  portEXIT_CRITICAL(&s_lock);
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
  uint8_t reason = 0;
  ERR_TRY(resume_all(&reason));
  return reason != 0 ? SYS_EVENT_PUBLISH(SYS_EV_SAFE_LEFT, SYS_DEVICE_ID_NONE, reason) : NULL;
}

void sys_system_safe_state_get(uint8_t* reason, uint32_t* for_ms) {
  portENTER_CRITICAL(&s_lock);
  const TickType_t since = s_sys.safe_since;
  *reason = s_sys.safe_reason;
  portEXIT_CRITICAL(&s_lock);
  *for_ms = *reason == 0 ? 0u : (uint32_t)pdTICKS_TO_MS(xTaskGetTickCount() - since);
}

/* ----------------------------------------------------------------------------
 * Dead-man: the end of a session that has it on (sys_session.md "The dead-man") requests the safe state.
 * ------------------------------------------------------------------------- */

/**
 * @brief Broadcasts a fire-and-forget command to every open board session except `except`.
 * @param[in] req    Encoded command frame.
 * @param[in] len    Frame length in bytes.
 * @param[in] flags  Router flags (e.g., ROUTER_FLAG_URGENT).
 * @param[in] except Peer source ID to skip, or CMD_SRC_NONE.
 */
static void broadcast(const uint8_t* req, uint32_t len, uint8_t flags, uint8_t except) {
  err_report(sys_session_broadcast_except((cmd_in_t){req, len}, flags, except));
}

void sys_system_broadcast_time_except(uint8_t except) {
  const uint64_t unix_ms = board_time_unix_ms();
  if (unix_ms == 0) {
    return;
  }
  uint8_t req[3 + sizeof(unix_ms)] = {MODULE_ID_SYS, CMD_DIR_WRITE, SYS_OP_TIME};
  memcpy(req + 3, &unix_ms, sizeof(unix_ms));
  broadcast(req, sizeof(req), 0, except);
}

void sys_system_broadcast_time(void) {
  sys_system_broadcast_time_except(CMD_SRC_NONE);
}

/**
 * @brief Periodic timer callback: broadcasts this board's wall-clock time to open board sessions.
 * @param[in] arg Unused.
 */
static void on_time_tick(void* arg) {
  (void)arg;
  sys_system_broadcast_time();
}

/**
 * @brief Event callback for SESSION_EV_REACHED: broadcasts current wall-clock time when a board session comes up.
 * @param[in] event Session event.
 * @param[in] ctx   Unused.
 * @return NULL.
 */
static err_h on_reached(const sys_event_t* event, void* ctx) {
  (void)ctx;
  const uint8_t peer = (uint8_t)event->key.source;
  if (peer >= CMD_SRC_BOARD_FIRST && peer <= CMD_SRC_BOARD_LAST) {
    sys_system_broadcast_time();
  }
  return NULL;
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
    sys_system_request_safe_state(SYS_SAFE_DEADMAN, SYS_DEVICE_ID_NONE);
    const uint8_t req[] = {MODULE_ID_SYS, CMD_DIR_WRITE, SYS_OP_STOP};
    broadcast(req, sizeof(req), ROUTER_FLAG_URGENT, CMD_SRC_NONE);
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
  uint16_t handle = 0;
  err_boot(sys_event_subscribe(SESSION_GONE_FILTER, on_gone, NULL, SYS_EVENT_RUN_INLINE, &handle));
  err_boot(sys_event_subscribe(SESSION_REACHED_FILTER, on_reached, NULL, SYS_EVENT_RUN_INLINE, &handle));
  board_timer_init(&s_sys.restart_timer, restart_now, NULL);
  board_timer_init(&s_sys.finish_timer, on_finish, NULL);
  board_timer_init(&s_sys.time_timer, on_time_tick, NULL);
  board_timer_start(&s_sys.time_timer, CONFIG_SYS_SYSTEM_TIME_PERIOD_S * 1000u);
}
