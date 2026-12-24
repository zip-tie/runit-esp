/**
 * @file vm_event.c
 * @brief VM event bridge (vm_event.h): wildcard inline listener, queue, per-pass snapshot and overflow accounting.
 */

#include "vm_event.h"
#include <string.h>
#include "kconfig/vm_core.h"
#include "vm_errors.h"
#include "vm_exec.h"
#include "stats_counter.h"
#include "sys_device.h"
#include "utils.h"

/** @brief Lock-free queue carrying vm_event_t items from inline event publishers to the VM task. */
U_QUEUE_DEFINE(s_vm_event_q, CONFIG_VM_EVENT_DEPTH, sizeof(vm_event_t));

/** @brief Per-pass snapshot, drop counters and active listening flag. */
static struct {
  vm_event_t cycle[CONFIG_VM_EVENT_DEPTH];  /**< This pass's events: VM task only, read lock-free by blocks */
  uint8_t cycle_cnt;                        /**< Number of events in cycle[] */
  stats_counter_t dropped;                  /**< Events the full queue lost: publishers count, the VM task takes */
  volatile uint16_t drop_source;            /**< Source ID of the last dropped event */
  bool overflowing;                         /**< True while in an already-reported drop streak (VM task only) */
  volatile bool wanted;                     /**< Loaded program contains at least one ON_EVENT block */
} s_vm_event;

STATS_COUNTER_REGISTER(STATS_VM_EVENTS_LOST, MODULE_ID_VM, 1, s_vm_event.dropped)  //@alias Events the program lost @description Events that came faster than the program takes them

/**
 * @brief Inline wildcard subscriber: pushes every event into s_vm_event_q while `wanted` is true and the program is
 * started. An event is a pulse of one pass: one from before the start is no news to the program.
 *
 * When the program has no ON_EVENT block nothing is queued, avoiding spurious overflow reports during safe-state
 * sweeps that suspend every device.
 *
 * @param[in] ev  Published system event.
 * @param[in] ctx Unused.
 * @return NULL.
 */
static err_h on_event(const sys_event_t* ev, void* ctx) {
  (void)ctx;
  if (!s_vm_event.wanted || vm_exec_mode() == VM_RUN_STOPPED) {
    return NULL;
  }
  vm_event_t e = {.key = ev->key};
  if (ev->len >= sizeof(e.value)) memcpy(&e.value, ev->data, sizeof(e.value));
  if (xQueueSend(s_vm_event_q, &e, NO_WAIT) != pdTRUE) {
    s_vm_event.drop_source = ev->key.source;
    stats_counter_add(&s_vm_event.dropped, 1);
  }
  return NULL;
}

void vm_event_init(void) {
  sys_event_listen_boot(SYS_EVENT_FILTER(SYS_EVENT_ANY_TAG), on_event, SYS_EVENT_RUN_INLINE);
}

// The rule of a subscription (sys_event_match) on the event's key; the snapshot keeps no flags.
bool vm_event_matches(const sys_event_key_t* filter, const vm_event_t* ev) {
  const sys_event_t e = {.key = ev->key};
  return sys_event_match(filter, &e);
}

void vm_event_drain(void) {
  uint8_t n = 0;
  while (n < CONFIG_VM_EVENT_DEPTH && xQueueReceive(s_vm_event_q, &s_vm_event.cycle[n], NO_WAIT)) n++;
  s_vm_event.cycle_cnt = n;
}

uint8_t vm_event_count(void) {
  return s_vm_event.cycle_cnt;
}

const vm_event_t* vm_event_at(uint8_t i) {
  return (i < s_vm_event.cycle_cnt) ? &s_vm_event.cycle[i] : NULL;
}

void vm_event_listen(bool on) {
  s_vm_event.wanted = on;
}

err_h vm_event_take_overflow(void) {
  const uint32_t dropped = stats_counter_take(&s_vm_event.dropped);
  if (dropped == 0) {
    s_vm_event.overflowing = false;  // a pass with no drop ends the run
    return NULL;
  }
  if (s_vm_event.overflowing) return NULL;  // one report per run of drops, as a block's failures
  s_vm_event.overflowing = true;
  return ERR_NEW(ERR_VM_EVENT_OVERFLOW, .source = s_vm_event.drop_source, .depth = CONFIG_VM_EVENT_DEPTH,
                 .dropped = dropped > UINT16_MAX ? UINT16_MAX : (uint16_t)dropped);
}

void vm_event_clear(void) {
  s_vm_event.cycle_cnt = 0;
  xQueueReset(s_vm_event_q);
  (void)stats_counter_take(&s_vm_event.dropped);  // forgotten with the events
  s_vm_event.overflowing = false;
}

void vm_event_reset(void) {
  vm_event_clear();
  s_vm_event.wanted = false;  // the next program says again (its ON_EVENT blocks)
}
