/**
 * @file sys_device_policy.c
 * @brief Per-device fault response policy engine (sys_device_policy.h): tracks device lifecycle events, queues
 * actionable error chains and executes responses on the dedicated policy task.
 */

#include "sys_device_policy.h"

#include "err_record.h"
#include "kconfig/sys_device_policy.h"
#include "sys_device.h"
#include "sys_device_driver.h"
#include "sys_device_events.h"
#include "sys_actions.h"
#include "sys_system.h"
#include "router_queue_errors.h"
#include "utils.h"

/** @brief Action class prefix reserved for built-in policy responses rather than stored records. */
#define RESPONSE_CLASS 0xFFu

/* ----------------------------------------------------------------------------
 * The policies, by device ID. The error path reads one without the registry lock (an op holding it may wait for the
 * reporting task), so the table has a short critical section of its own.
 * ------------------------------------------------------------------------- */

/** @brief Policy table indexed by device ID, kept in PSRAM BSS. */
static struct {
  struct {
    sys_device_error_policy_t policy;  /**< Configured importance and per-severity actions */
    bool present;                      /**< true while device exists (CREATED, not yet REMOVED) */
    uint8_t gen;                       /**< Device generation from CREATED: guards against stale REMOVED */
  } e[SYS_DEVICE_COUNT];               /**< Per-device entries */
} s_pol U_PSRAM_BSS;

/** @brief Spinlock guarding s_pol for lock-free reads from the error sink without taking the device registry lock. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

/** @brief Ringbuffer carrying serialized error records from reporting tasks to the policy task. */
U_RINGBUFFER_DEFINE(sys_device_policy_ring, CONFIG_SYS_DEVICE_POLICY_QUEUE_BYTES, RINGBUF_TYPE_NOSPLIT);

/** @brief Task handle and stack for the asynchronous fault-response task. */
U_TASK_DEFINE(sys_device_policy_task_h, CONFIG_SYS_DEVICE_POLICY_TASK_STACK);

bool sys_device_policy_get(uint8_t id, sys_device_error_policy_t* out) {
  if (id >= SYS_DEVICE_COUNT) {
    return false;
  }
  taskENTER_CRITICAL(&s_mux);
  const bool present = s_pol.e[id].present;
  if (present) {
    *out = s_pol.e[id].policy;
  }
  taskEXIT_CRITICAL(&s_mux);
  return present;
}

/**
 * @brief Tells whether `action` is a built-in policy response (class RESPONSE_CLASS) rather than a stored action ID.
 * @param[in] action Action value from sys_device_error_policy_t::actions.
 * @return true for a built-in response.
 */
static bool is_response(uint32_t action) {
  return (action >> 24) == RESPONSE_CLASS;
}

err_h sys_device_policy_set(uint8_t id, const sys_device_error_policy_t* p) {
  ERR_CHECK_RANGE(p->importance, SYS_DEVICE_IMPORTANCE_NONE, SYS_DEVICE_IMPORTANCE_CRITICAL);
  for (uint32_t i = 0; i < SYS_DEVICE_ERR_LEVELS; i++) {
    const uint32_t a = p->actions[i];
    ERR_CHECK(!is_response(a) || a == SYS_DEVICE_RESPONSE_SUSPEND || a == SYS_DEVICE_RESPONSE_RESET, ERR_BAD_ARG);
  }
  bool present = false;
  if (id < SYS_DEVICE_COUNT) {
    taskENTER_CRITICAL(&s_mux);
    present = s_pol.e[id].present;
    if (present) {
      s_pol.e[id].policy = *p;
    }
    taskEXIT_CRITICAL(&s_mux);
  }
  ERR_CHECK(present, ERR_DEV_NOT_FOUND, .id = id);
  return NULL;
}

/* ----------------------------------------------------------------------------
 * Following the registry: CREATED gives the default policy, REMOVED takes it away. Two tasks may publish the REMOVED
 * of a device and the CREATED of the next one with its ID in either order, so each carries the slot's generation: a
 * REMOVED counts only for the device whose CREATED was taken.
 * ------------------------------------------------------------------------- */

/**
 * @brief Inline device lifecycle listener: creates default policy (LOW) on CREATED and clears it on matching REMOVED.
 * @param[in] event SYS_DEVICE_EV_CREATED or SYS_DEVICE_EV_REMOVED.
 * @param[in] ctx   Unused.
 * @return NULL.
 */
static err_h on_device(const sys_event_t* event, void* ctx) {
  (void)ctx;
  const uint16_t id = event->key.source;
  if (id >= SYS_DEVICE_COUNT) {
    return NULL;
  }
  const bool created = event->key.tag == SYS_DEVICE_EV_CREATED;
  const uint8_t gen = created ? SYS_EVENT_DATA(event, SYS_DEVICE_EV_CREATED)->gen
                              : SYS_EVENT_DATA(event, SYS_DEVICE_EV_REMOVED)->gen;
  taskENTER_CRITICAL(&s_mux);
  if (created) {
    s_pol.e[id].present = true;
    s_pol.e[id].gen = gen;
    s_pol.e[id].policy = (sys_device_error_policy_t){.importance = SYS_DEVICE_IMPORTANCE_LOW};
  } else if (s_pol.e[id].gen == gen) {
    s_pol.e[id].present = false;  // a REMOVED of an earlier device with this ID leaves the one that is there
  }
  taskEXIT_CRITICAL(&s_mux);
  return NULL;
}

/* ----------------------------------------------------------------------------
 * The response to a reported chain: the policy's task
 * ------------------------------------------------------------------------- */

/**
 * @brief Checks whether error severity `sev` passes a device's configured `importance` filter.
 * @param[in] importance sys_device_importance_e.
 * @param[in] sev        Error severity (ERR_SEV_*).
 * @return true if admitted.
 */
static bool admitted(uint8_t importance, uint8_t sev) {
  if (importance == SYS_DEVICE_IMPORTANCE_NONE || sev == ERR_SEV_NONE) {
    return false;
  }
  return sev == ERR_SEV_CRITICAL || (uint32_t)sev + importance > ERR_SEV_CRITICAL;
}

/**
 * @brief Runs a built-in policy response (SUSPEND or RESET) directly on the failing device.
 * @param[in] id     Device ID.
 * @param[in] action SYS_DEVICE_RESPONSE_*.
 * @return NULL on success, ERR_BAD_ARG, or the device write error.
 */
static err_h run_response(uint8_t id, uint32_t action) {
  switch (action) {
    case SYS_DEVICE_RESPONSE_SUSPEND:
      return sys_device_write(id, CONTRACT_SYS_DEVICE_OP_SUSPEND, NULL, 0);
    case SYS_DEVICE_RESPONSE_RESET:
      return sys_device_write(id, CONTRACT_SYS_DEVICE_OP_RESET, NULL, 0);
    default:
      return ERR_NEW(ERR_BAD_ARG);
  }
}

/**
 * @brief Queues a stored action record on the router unless the chain originated from a failing step of that very
 * action (preventing feedback loops).
 * @param[in] action Stored record ID.
 * @param[in] chain  Error chain being handled.
 * @return NULL if skipped or queued, or sys_actions_request() error.
 */
static err_h run_action(uint32_t action, err_h chain) {
  uint32_t left = ERR_CHAIN_MAX;
  for (err_h n = chain; n != NULL && left-- > 0; n = err_cause(n)) {
    if (err_tag(n) == ERR_ACTION_STEP && ERR_DATA(n, ERR_ACTION_STEP)->id == action) {
      return NULL;
    }
  }
  return sys_actions_request(action, false);
}

/**
 * @brief Executes the device's configured response (built-in or stored action) and wraps any failure.
 * @param[in] id     Device ID.
 * @param[in] sev    Admitted severity.
 * @param[in] action Built-in response or stored record ID.
 * @param[in] chain  Error chain being handled.
 * @return NULL on success, or error wrapped in ERR_DEV_FAULT_RESPONSE.
 */
static err_h device_fault(uint8_t id, uint8_t sev, uint32_t action, err_h chain) {
  err_h err = is_response(action) ? run_response(id, action) : run_action(action, chain);
  if (err != NULL) {
    err = ERR_WRAP(err, ERR_DEV_FAULT_RESPONSE, .id = id, .sev = sev, .stage = SYS_DEVICE_FAULT_STAGE_ACTION,
                   .action = action);
  }
  return err;
}

/**
 * @brief Checks whether the chain already contains ERR_DEV_FAULT_RESPONSE (to avoid recursive policy runs).
 * @param[in] chain Error chain.
 * @return true if ERR_DEV_FAULT_RESPONSE is present.
 */
static bool is_response_failure(err_h chain) {
  return err_find(chain, ERR_DEV_FAULT_RESPONSE) != NULL;
}

/**
 * @brief Runs one half of the fault policy along an error chain from outermost node inward: the safe state (on the
 * reporting task, which only requests it) or the devices' actions (on the policy task).
 *
 * Each device (ERR_DEV_ID) is visited once at its first mention with severity from there down; importance NONE or
 * ERR_REMOTE stops the walk. A critical node requests the safe state at most once per chain.
 *
 * @param[in]  chain  Error chain to inspect.
 * @param[in]  act    true: run the actions; false: request the safe state and set `*needed`.
 * @param[out] needed Set to true when at least one device has an action to run.
 * @return First action failure when `act` is true, else NULL.
 */
static err_h walk(err_h chain, bool act, bool* needed) {
  err_h first = NULL;
  uint64_t handled = 0;  // bit i: device i handled already
  bool any_device = false;
  bool system_done = false;
  uint32_t left = ERR_CHAIN_MAX;
  *needed = false;
  for (err_h n = chain; n != NULL && left-- > 0; n = err_cause(n)) {
    if (err_tag(n) == ERR_REMOTE) {
      break;  // below it the chain is another board's: its device IDs are not this board's
    }
    if (err_tag(n) != ERR_DEV_ID) {
      // A critical failure above every device: nobody to attribute it to.
      if (!any_device && !system_done && err_sev(n) == ERR_SEV_CRITICAL) {
        system_done = true;
        if (!act) {
          sys_system_request_safe_state(SYS_SAFE_FAULT, SYS_DEVICE_ID_NONE);
        }
      }
      continue;
    }
    const uint8_t id = ERR_DATA(n, ERR_DEV_ID)->id;
    sys_device_error_policy_t p;
    const bool found = sys_device_policy_get(id, &p);
    if (found && p.importance == SYS_DEVICE_IMPORTANCE_NONE) {
      break;  // a device under test: its errors and every deeper cause are ignored (the chain is still logged)
    }
    if (id < SYS_DEVICE_COUNT) {
      const uint64_t bit = 1ULL << id;
      if ((handled & bit) != 0) {
        continue;
      }
      handled |= bit;
    }
    any_device = true;
    // The error as this device sees it: from its node down (ERR_DEV_ID / ERR_DEV_OP add nothing, they are NONE).
    const uint8_t sev = err_chain_sev(n);
    // Gone (a failed CREATE): only a critical error gets a response, without an action.
    if (!(found ? admitted(p.importance, sev) : sev == ERR_SEV_CRITICAL)) {
      continue;
    }
    const uint32_t action = found ? p.actions[sev - ERR_SEV_LOW] : 0u;
    if (sev == ERR_SEV_CRITICAL && !system_done) {
      system_done = true;
      if (!act) {
        sys_system_request_safe_state(SYS_SAFE_FAULT, id);
      }
    }
    if (action != 0) {
      *needed = true;
      if (act) {
        ERR_KEEP_FIRST(first, device_fault(id, sev, action, chain));
      }
    }
  }
  return first;
}

/* The reporting task's side. The task may be inside a device op (it holds that device's lock), so no action runs here:
 * the chain goes to the policy's task as a record, when a device has one. The safe state is requested right here: it
 * never waits, and neither a full queue nor a record cut short can lose it. */
err_h sys_device_policy_handle(err_h chain) {
  if (chain == NULL || is_response_failure(chain) || xTaskGetCurrentTaskHandle() == sys_device_policy_task_h) {
    return NULL;  // a response's own failure, or an error reported while a response runs: no loops
  }
  bool needed = false;
  err_free(walk(chain, false, &needed));
  if (!needed) {
    return NULL;
  }
  uint8_t rec[ERR_RECORD_MAX];
  const uint32_t len = err_record(chain, rec, sizeof(rec));
  const bool queued = len > 0 && xRingbufferSend(sys_device_policy_ring, rec, len, NO_WAIT) == pdTRUE;
  ERR_CHECK(queued, ERR_DEV_FAULT_RESPONSE, .id = SYS_DEVICE_ID_NONE, .sev = err_chain_sev(chain),
            .stage = SYS_DEVICE_FAULT_STAGE_QUEUE, .action = 0u);
  return NULL;
}

/**
 * @brief Policy task entry point: pops queued error records, reconstructs each chain and executes walk().
 * @param[in] arg Unused.
 */
static void policy_task(void* arg) {
  (void)arg;
  while (1) {
    size_t size = 0;
    void* p = xRingbufferReceive(sys_device_policy_ring, &size, portMAX_DELAY);
    if (p == NULL) {
      continue;
    }
    uint8_t rec[ERR_RECORD_MAX];
    if (size > sizeof(rec)) {
      size = sizeof(rec);
    }
    memcpy(rec, p, size);  // a copy, so the ring's room is free again before the response runs
    vRingbufferReturnItem(sys_device_policy_ring, p);

    err_h chain = NULL;
    err_report(err_record_parse(rec, (uint32_t)size, &chain));  // a record cut short still gives the nodes it has
    bool needed = false;
    err_report(walk(chain, true, &needed));
    err_free(chain);
  }
}

/** @brief Constructor: subscribes to device lifecycle events and starts policy_task before app_main. */
__attribute__((constructor)) static void policy_start(void) {
  uint16_t handle;
  err_boot(sys_event_subscribe((sys_event_key_t){.tag = SYS_DEVICE_EV_CREATED, .source = SYS_EVENT_ANY_SOURCE,
                                                 .channel = SYS_EVENT_ANY_CHANNEL},
                               on_device, NULL, SYS_EVENT_RUN_INLINE, &handle));
  err_boot(sys_event_subscribe((sys_event_key_t){.tag = SYS_DEVICE_EV_REMOVED, .source = SYS_EVENT_ANY_SOURCE,
                                                 .channel = SYS_EVENT_ANY_CHANNEL},
                               on_device, NULL, SYS_EVENT_RUN_INLINE, &handle));
  U_TASK_START(sys_device_policy_task_h, policy_task, NULL, CONFIG_SYS_DEVICE_POLICY_TASK_PRIO);
}
