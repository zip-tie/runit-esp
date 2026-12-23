/**
 * @file sys_session_events.h
 * @brief The events of the sessions: module MODULE_ID_SESSION (0x2C, declared in sys_session_id.h), source the
 * peer's id, channel 0. They run inline, on the context that noticed it (a driver's RX task, the board timers'
 * task, the caller of sys_session_detach): a listener drops what it keeps for that peer and never blocks.
 *
 *   REACHED - a session opened with the peer (each side has the other's hello)
 *   GONE    - the open session with the peer ended (the dead-man's silence, the provider down, a new boot, the peer's
 *             side ended, NO_SESSION, detach); `safety` 1: it had the safety flag (sys_system's safe state answers
 *             it); `provider` its provider; `silent` 1: the dead-man's silence ended it (the peer is gone, its link
 *             may still be up)
 *   LEFT    - the peer leaves on purpose (sys_session_leave, its BYE); `provider` its session's provider
 *   IDENTITY - this board took another id or name (board_id_apply): the source is its id now; a listener takes the
 *             name from board_name() (the BLE's advertisement, the MQTT client's name)
 * @usage sys_event_listen_boot(SYS_EVENT_FILTER(SESSION_EV_GONE), on_gone, SYS_EVENT_RUN_INLINE);
 */
#pragma once

#include "sys_event.h"
#include "sys_session_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The session events: X(P, NAME, code, flags, { payload }) (sys_event.h). Event codes are wire format. */
#define SESSION_EVENTS(X, P)                                                   \
  X(P, REACHED, 0x01, 0, {})                                                   \
  X(P, GONE,    0x02, 0, { uint8_t safety; uint8_t provider; uint8_t silent; }) \
  X(P, LEFT,    0x03, 0, { uint8_t provider; })                                \
  X(P, IDENTITY, 0x04, 0, {})

SYS_EVENTS_DECLARE(SESSION, MODULE_ID_SESSION, SYS)

#ifdef __cplusplus
}
#endif
