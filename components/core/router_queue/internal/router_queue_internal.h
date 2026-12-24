/**
 * @file router_queue_internal.h
 * @brief Between router_queue.c (the queue, the port) and router_request.c (this board's calls). Not on the public
 * include path.
 */

#pragma once

#include <stdint.h>

#include "cmd.h"
#include "data_matrix.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The router's port (ROUTER_PORT): its answers and this board's calls go out of it. */
extern data_matrix_port_t router_port;

/** @brief An ANSWER that came in on the router's port from `from`: it ends this board's call with its seq, if any. */
void router_request_answer(data_matrix_port_id_t from, const cmd_hdr_t* hdr, const uint8_t* body, uint32_t len);

/**
 * @brief Gives the turn away before the calling command waits for another board or for room for its answer, so the
 * other normal commands go on. Nothing on a task that has no turn. The command gets it back by router_turn_resume,
 * never at the end of the wait: it may hold a lock (a device's) that the command in the turn waits for.
 */
void router_turn_pass(void);

/** @brief Starts the calls' timer (their timeouts). The router's constructor, before app_main. */
void router_request_init(void);

#ifdef __cplusplus
}
#endif
