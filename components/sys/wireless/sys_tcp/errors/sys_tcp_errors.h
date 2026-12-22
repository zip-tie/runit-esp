/**
 * @file sys_tcp_errors.h
 * @brief Error definitions for the TCP client sockets (MODULE_ID_TCP).
 *
 * Declared via X-Macros for automatic generation of enum tags, packed payload
 * types, compile-time assertions, duplicate ID checks, and logger metadata.
 */

#pragma once

#include "errors.h"
#include "sys_tcp_id.h"

/**
 * @brief The TCP client sockets' error map: one X-Macro row per error (tag, ID, severity, payload).
 * @param X Called once per row with (M, tag, ID, severity, payload).
 * @param M The map's first argument, passed through to X.
 */
#define ERR_SYS_TCP_MAP(X, M)                                                                                         \
  X(M, ERR_TCP_BAD_ARG,  1, ERR_SEV_HIGH,   {}) /* NULL socket or host */                                             \
  X(M, ERR_TCP_RESOLVE,  2, ERR_SEV_MEDIUM, {}) /* the host name not resolved */                                      \
  X(M, ERR_TCP_CONNECT,  3, ERR_SEV_MEDIUM, { int32_t err_no; }) /* the connect refused or failed */                  \
  X(M, ERR_TCP_TIMEOUT,  4, ERR_SEV_MEDIUM, { uint32_t timeout_ms; }) /* the host did not answer the connect */

ERR_TAGS_DECLARE(MODULE_ID_TCP, ERR_SYS_TCP_MAP)
