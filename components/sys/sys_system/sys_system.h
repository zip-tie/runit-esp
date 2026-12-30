/**
 * @file sys_system.h
 * @brief System commands, safe state and dead-man handling (sys_system.md).
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "errors.h"
#include "utils.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The board's system commands (MODULE_ID_SYS) and the two things they control: the safe state and the
 * dead-man (sys_system.md). The safe state is one switch for the whole board: latched (sys_device_safe_set: nothing can
 * start an output), then the event SAFE (sys_system_events.h: the VM stops), then every device suspended. Only
 * sys_system_leave_safe_state lets it go.
 */

/** @brief Reason why the board entered the safe state. */
//#ref-enum @alias Safe State Reason
typedef enum sys_system_safe_reason_e : uint8_t {
  SYS_SYSTEM_SAFE_STOP = 1,     //@alias Stop @description sys STOP command
  SYS_SYSTEM_SAFE_DEADMAN = 2,  //@alias Deadman @description A client's session ended (silence past the dead-man's time, its link lost)
  SYS_SYSTEM_SAFE_POWER = 3,    //@alias Power fault @description The power manager's response to a power fault (its response matrix: safe state)
  SYS_SYSTEM_SAFE_FAULT = 4,    //@alias Device fault @description A device's critical error (the device error policy)
} sys_system_safe_reason_e;

/**
 * @brief Enters the safe state for `reason` and waits until it is done: latched, the reason and the time noted (SYS
 * SAFE) until sys_system_leave_safe_state, the event SAFE published inline (its listeners stop what writes to the
 * devices), then every device suspended (sys_device_sweep SUSPEND; a device's failure does not stop the others', a busy
 * one is tried again until it is suspended). On a router task, outside a device's op and with no lock held: a sweep
 * takes every device's lock. Anyone else: sys_system_request_safe_state.
 * @param[in] reason Why the board enters the safe state
 * @param[in] device The device whose error caused it (SAFE's source), SYS_DEVICE_ID_NONE when none
 * @return The sweep's error (the devices it reached are suspended all the same), or the publish's
 */
MUST_USE err_h sys_system_enter_safe_state(sys_system_safe_reason_e reason, uint8_t device);

/**
 * @brief Latches the safe state now and has the router's urgent task do the rest of sys_system_enter_safe_state. Never
 * waits and never gets lost: any task, inside a device's op or with a lock held. While the board is in the safe state it
 * notes the new reason and publishes SAFE, with no new sweep.
 * @param[in] reason Why the board enters the safe state
 * @param[in] device The device whose error caused it (SAFE's source), SYS_DEVICE_ID_NONE when none
 */
void sys_system_request_safe_state(sys_system_safe_reason_e reason, uint8_t device);

/**
 * @brief The latch let go, every device resumed (sys_device_sweep RESUME), then the note cleared and SAFE_LEFT published
 * (channel the reason it was in; nothing when the board was not in it). All or nothing: when a device's resume fails, or
 * the safe state is entered again meanwhile, the board stays in it with every device suspended. On a router task, like
 * sys_system_enter_safe_state.
 * @return The first device's error, ERR_DEV_SAFE_STATE when an entry is under way, or the publish's
 */
MUST_USE err_h sys_system_leave_safe_state(void);

/**
 * @brief The safe state as noted: the reason of the last entry (0 = not in it) and how long ago, in ms.
 * @param[out] reason sys_system_safe_reason_e of the last entry, 0: not in the safe state
 * @param[out] for_ms Milliseconds since the entry
 */
void sys_system_safe_state_get(sys_system_safe_reason_e* reason, uint32_t* for_ms);

/**
 * @brief Sets this board's clock and decides who hears it, so an event's t_ms compares across boards. A time a client (or
 * this board itself) gave goes to every other board now, and again when a board is reached and periodically. A time that
 * came from a board is passed on only when this board had none, so it goes round no ring of boards. Any task.
 * @param[in] unix_ms UTC in ms since 1970
 * @param[in] from    Who gave it (CMD_SRC_*); it is not sent back there
 * @return NULL; ERR_BAD_ARG when the clock refuses it
 */
MUST_USE err_h sys_system_time_set(uint64_t unix_ms, uint8_t from);

/**
 * @brief Publishes STARTED once every command queued before this call has run: at boot, after the profile's and the
 * project's records are queued. A client may be connected before them, and what it asked then is out of date.
 * @return NULL, or the queue's error (nothing is published)
 */
MUST_USE err_h sys_system_tell_started(void);

/** @brief Restarts the board RESTART_DELAY_MS from now, so the answer of the command that asks leaves first. */
void sys_system_restart_later(void);

#ifdef __cplusplus
}
#endif
