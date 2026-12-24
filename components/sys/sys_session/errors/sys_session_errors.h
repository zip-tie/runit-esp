/**
 * @file sys_session_errors.h
 * @brief Errors of sys_session (MODULE_ID_SESSION). A tag about a board carries its id; one about a request its
 *        seq (the source's). A provider that is busy, down or too short reports its provider's own
 *        ERR_PROV_BUSY / _DOWN / _TOO_LONG.
 */
#pragma once

#include "errors.h"
#include "sys_session_id.h"

#define ERR_SYS_SESSION_MAP(X, M)                                                                                                      \
  X(M, ERR_SESSION_ID_TAKEN,    1, ERR_SEV_HIGH,   { uint8_t board; }) /* hello: two boards with one id, or an id of the wrong kind */ \
  X(M, ERR_SESSION_NO_ROUTE,    2, ERR_SEV_MEDIUM, { uint8_t dst; }) /* no session leads to dst */                                     \
  X(M, ERR_SESSION_NOT_FRAMED,  3, ERR_SEV_MEDIUM, {}) /* attach: no provider, or a raw one: no whole frame */                           \
  X(M, ERR_SESSION_RELAY,       4, ERR_SEV_MEDIUM, { uint8_t src; uint8_t dst; }) /* FORWARD: board src asked for dst: a command goes one board far */ \
  X(M, ERR_SESSION_CLIENT_TAKEN, 5, ERR_SEV_MEDIUM, { uint8_t client; }) /* hello: a client with the id of one that has an open session */

ERR_TAGS_DECLARE(MODULE_ID_SESSION, ERR_SYS_SESSION_MAP)
