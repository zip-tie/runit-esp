/**
 * @file sys_system_events.h
 * @brief System events (MODULE_ID_SYS, lane SYS): SAFE, SAFE_LEFT and STARTED.
 */

#pragma once

#include "sys_event.h"
#include "sys_system_id.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Events of the system (module MODULE_ID_SYS, lane SYS).
 *   SAFE - the board enters the safe state, or got another reason to be in it; channel = the reason
 *          (sys_system_safe_reason_e), source = the device whose error caused it (reason FAULT), else SYS_DEVICE_ID_NONE. Published inline before
 *          the devices are suspended, so a listener stops what writes to them first (the VM stops its program). A
 *          listener runs on a router task (the urgent one, unless a STOP came as an ordinary command): it only asks for its stop and never waits for it.
 *   SAFE_LEFT - the board left the safe state (sys_system_leave_safe_state: every device resumed); channel = the
 *          reason it was in, source SYS_DEVICE_ID_NONE. The program stays stopped: VM EXEC starts it.
 *   STARTED - the profile's and the project's records ran: the devices they make are there (sys_system_tell_started).
 *          Channel 0, source SYS_DEVICE_ID_NONE.
 * @usage sys_event_listen_boot(SYS_EVENT_FILTER(SYS_EV_SAFE), on_safe, SYS_EVENT_RUN_INLINE);
 */
#define SYS_EVENTS(X, P)                      \
  X(P, SAFE,      0x01, SYS_EVENT_NOTIFY, {}) \
  X(P, SAFE_LEFT, 0x02, SYS_EVENT_NOTIFY, {}) \
  X(P, STARTED,   0x03, SYS_EVENT_NOTIFY, {})

SYS_EVENTS_DECLARE(SYS, MODULE_ID_SYS, SYS)

#ifdef __cplusplus
}
#endif
