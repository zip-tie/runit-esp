/**
 * @file sys_event_stream.h
 * @brief The events as a port of the data matrix (sys_event_stream.md), EVENTS =
 * DATA_MATRIX_PORT(DATA_MATRIX_PORT_MODULE, MODULE_ID_SYS_EVENT), both ways, each packet [hdr PUSH, MODULE_ID_SYS_EVENT]
 * [sys_event_t]: the events that matter to the user (SYS_EVENT_NOTIFY) and the ones a peer follows go out as they are;
 * the events of other boards that come in are only passed on to every port linked from it but the one they came from,
 * never published here (their ids are the sender's). Where they go is its links: the sessions of the app and of other
 * boards.
 */
#pragma once

#include <stdint.h>

#include "data_matrix.h"
#include "errors.h"
#include "sys_event.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Sends the events matching `filter` (sys_event_match) out of EVENTS as well, for peer `owner`, until it
 * unfollows the key or its session ends. A key the owner follows already is not added again.
 * @param[in] owner  The peer's source ID; 0 is no peer
 * @param[in] filter The key to follow, each field exact or "any"
 * @return NULL; ERR_BAD_ARG for owner 0; ERR_FULL when CONFIG_SYS_EVENT_STREAM_FOLLOW_MAX keys are followed.
 */
MUST_USE err_h sys_event_stream_follow(uint8_t owner, const sys_event_key_t* filter);

/**
 * @brief Stops following `filter` for `owner`; nothing when it does not follow it.
 * @param[in] owner  The peer's source ID
 * @param[in] filter The key that was followed
 */
void sys_event_stream_unfollow(uint8_t owner, const sys_event_key_t* filter);

#ifdef __cplusplus
}
#endif
