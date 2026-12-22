/**
 * @file sys_tcp.h
 * @brief TCP client sockets over lwIP (the network sys_wifi joins): a socket is its user's, in the user's state, used
 * by one task with no lock. Open waits for the connect up to a timeout; send gives all the bytes or fails; receive
 * never waits.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sys_tcp_errors.h"

/** @brief A TCP socket: closed until sys_tcp_open. Start it with SYS_TCP_CLOSED. */
typedef struct sys_tcp {
    int fd; /**< The lwIP socket, -1 when closed. */
} sys_tcp_t;

/** @brief A closed socket. */
#define SYS_TCP_CLOSED { .fd = -1 }

/**
 * @brief Opens `sock` to `host` (a name or an IPv4 address) and `port`, closing it first when open, waiting up to
 * `timeout_ms` for the connect.
 * @param[in,out] sock       The socket to open; it is closed first when open.
 * @param         host       A host name or an IPv4 address, NUL-terminated.
 * @param         port       The TCP port.
 * @param         timeout_ms The wait for the connect [ms].
 * @return ERR_TCP_BAD_ARG, ERR_TCP_RESOLVE when the name is not found, ERR_TCP_TIMEOUT when the host does not answer
 * in time, ERR_TCP_CONNECT with the errno otherwise.
 */
err_h sys_tcp_open(sys_tcp_t *sock, const char *host, uint16_t port, uint32_t timeout_ms);

/**
 * @brief Closes `sock`, if open.
 * @param[in,out] sock The socket; its fd is set to -1.
 */
void sys_tcp_close(sys_tcp_t *sock);

/**
 * @brief Sends all of `data` (a stalled peer fails it after the send timeout).
 * @param sock The open socket.
 * @param data The bytes to send.
 * @param len  Number of bytes in `data`.
 * @return `len`, or -errno (-ENOTCONN when closed, -ECONNRESET when the peer closed).
 */
int sys_tcp_send(sys_tcp_t *sock, const uint8_t *data, size_t len);

/**
 * @brief Reads what has come, never waiting.
 * @param sock    The socket to read from.
 * @param[out] buf Receives the bytes read.
 * @param max_len Size of `buf` in bytes.
 * @return The count, 0 when nothing has come, or -errno (-ENOTCONN when closed, -ECONNRESET when the peer closed).
 */
int sys_tcp_receive(sys_tcp_t *sock, uint8_t *buf, size_t max_len);
