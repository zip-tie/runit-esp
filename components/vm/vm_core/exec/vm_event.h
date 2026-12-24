/**
 * @file vm_event.h
 * @brief System-event bridge into VM passes (ON_EVENT): queues system events and drains a per-pass snapshot.
 */

#pragma once
#include <sdkconfig.h>
#include "sys_event.h"
#include "errors.h"

/*
Events bridge system callbacks into the running VM pass:
  the publisher's task (an inline listener) -> [ s_vm_event_q ] -> vm_event_drain() -> [ this pass's snapshot ] (VM task)
Buffered as vm_event_t (the key and the first 4 bytes of the payload); valid for the duration of one scan cycle, lock-free to query.
*/

/** @brief One event of the snapshot: its key and its value (the first 4 payload bytes, 0 when it has fewer). */
typedef struct {
  sys_event_key_t key;  /**< Event tag, source and channel */
  int32_t value;        /**< First 4 payload bytes as int32_t (0 when payload is shorter) */
} vm_event_t;

/**
 * @brief Whether the event passes a filter of the ON_EVENT block, by the rule of a subscription (sys_event_match): the
 * tag (exact, SYS_EVENT_ANY_TAG, or EVT_TAG(module, SYS_EVENT_ANY_CODE) for any event of a module), the source and
 * the channel (each exact or SYS_EVENT_ANY_*). SYS_EVENT_ANY_NOTIFY matches nothing: the snapshot keeps no flags.
 * @param[in] filter Block event key filter.
 * @param[in] ev     Event from the current pass snapshot.
 * @return true when `ev` matches `filter`.
 */
bool vm_event_matches(const sys_event_key_t* filter, const vm_event_t* ev);

/**
 * @brief Number of events in current cycle snapshot.
 * @return Event count (0..CONFIG_VM_EVENT_DEPTH).
 */
uint8_t vm_event_count(void);

/**
 * @brief Event at index i of this cycle's snapshot, or NULL if out of bounds.
 * @param[in] i Zero-based snapshot index.
 * @return Pointer to event, or NULL when `i >= vm_event_count()`.
 */
const vm_event_t* vm_event_at(uint8_t i);

/** @brief Drain incoming queue into the current cycle snapshot (called at start of pass). */
void vm_event_drain(void);

/**
 * @brief Whether events are queued at all: on while the loaded program has an ON_EVENT block (the loader sets it).
 * @param[in] on true to capture incoming events into the VM queue.
 */
void vm_event_listen(bool on);

/**
 * @brief ERR_VM_EVENT_OVERFLOW for the events dropped (queue full) since the last call, or NULL: once per run of
 * passes with drops (a pass with none ends the run). VM task only.
 * @return Overflow error node, or NULL.
 */
MUST_USE err_h vm_event_take_overflow(void);

/** @brief Empties the queue and the snapshot; drops counted so far are not reported. Only while no pass runs. */
void vm_event_clear(void);

/** @brief Empties the queue and the snapshot and stops listening; drops counted so far are not reported. VM task only. */
void vm_event_reset(void);

/**
 * @brief Subscribes the VM to every system event (one wildcard listener, in the publisher's task, that fills the
 * queue). Called by the VM's constructor; it ends the boot when there is no room for the listener. Events are queued only while the program has an ON_EVENT block (vm_event_listen);
 * those blocks then match the per-pass snapshot by source, event and channel.
 */
void vm_event_init(void);
