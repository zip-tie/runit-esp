/**
 * @file sys_tcp.c
 * @brief TCP client sockets (sys_tcp.h): a non-blocking connect with a wait, then a blocking socket with a send
 * timeout, read without waiting.
 */
#include "sys_tcp.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/time.h>

#include "lwip/netdb.h"
#include "lwip/sockets.h"

ERR_MODULE_DEFINE(MODULE_ID_TCP, ERR_SYS_TCP_MAP)

/** @brief Send timeout, so a stalled peer cannot hold the sending task forever [ms]. */
#define TCP_SEND_TIMEOUT_MS 5000u

/**
 * @brief Waits for a non-blocking connect to finish.
 * @param fd         The socket whose connect is in progress.
 * @param timeout_ms The longest wait [ms].
 * @return 0 when connected, ETIMEDOUT after `timeout_ms`, else the errno of select or of the connect.
 */
static int wait_connected(int fd, uint32_t timeout_ms)
{
    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(fd, &wfds);
    struct timeval tv = { .tv_sec = (long)(timeout_ms / 1000u), .tv_usec = (long)((timeout_ms % 1000u) * 1000u) };

    int sel = select(fd + 1, NULL, &wfds, NULL, &tv);
    if (sel <= 0) {
        return (sel == 0) ? ETIMEDOUT : errno;
    }
    int so_err = 0;
    socklen_t so_len = sizeof(so_err);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) < 0) {
        return errno;
    }
    return so_err;
}

/**
 * @brief Connects a blocking socket to `addr`, with the connect waited for up to `timeout_ms`; sets the socket options.
 * @param addr       The address to connect to.
 * @param timeout_ms The longest wait for the connect [ms].
 * @param[out] err_no Receives 0 on success, else the errno of the failed step.
 * @return The socket, or -1 with `*err_no` set.
 */
static int connect_addr(const struct addrinfo *addr, uint32_t timeout_ms, int *err_no)
{
    int fd = socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
    if (fd < 0) {
        *err_no = errno;
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    *err_no = 0;
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        *err_no = errno;
    } else if (connect(fd, addr->ai_addr, addr->ai_addrlen) < 0) {
        *err_no = (errno == EINPROGRESS) ? wait_connected(fd, timeout_ms) : errno;
    }
    if (*err_no == 0 && fcntl(fd, F_SETFL, flags) < 0) {
        *err_no = errno;
    }
    if (*err_no != 0) {
        (void)close(fd);
        return -1;
    }

    int on = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    (void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
    struct timeval snd = { .tv_sec = (long)(TCP_SEND_TIMEOUT_MS / 1000u), .tv_usec = 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd, sizeof(snd));
    return fd;
}

err_h sys_tcp_open(sys_tcp_t *sock, const char *host, uint16_t port, uint32_t timeout_ms)
{
    if (sock == NULL || host == NULL) {
        return ERR_NEW(ERR_TCP_BAD_ARG);
    }
    sys_tcp_close(sock);

    char port_str[6];
    (void)snprintf(port_str, sizeof(port_str), "%u", (unsigned int)port);
    const struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM, .ai_protocol = IPPROTO_TCP };
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || res == NULL) {
        return ERR_NEW(ERR_TCP_RESOLVE);
    }

    int err_no = EHOSTUNREACH;
    for (const struct addrinfo *it = res; it != NULL && sock->fd < 0; it = it->ai_next) {
        sock->fd = connect_addr(it, timeout_ms, &err_no);
    }
    freeaddrinfo(res);

    if (sock->fd >= 0) {
        return NULL;
    }
    if (err_no == ETIMEDOUT) {
        return ERR_NEW(ERR_TCP_TIMEOUT, .timeout_ms = timeout_ms);
    }
    return ERR_NEW(ERR_TCP_CONNECT, .err_no = err_no);
}

void sys_tcp_close(sys_tcp_t *sock)
{
    if (sock != NULL && sock->fd >= 0) {
        (void)shutdown(sock->fd, SHUT_RDWR);
        (void)close(sock->fd);
        sock->fd = -1;
    }
}

int sys_tcp_send(sys_tcp_t *sock, const uint8_t *data, size_t len)
{
    if (sock == NULL || sock->fd < 0) {
        return -ENOTCONN;
    }
    size_t sent = 0u;
    while (sent < len) {
        ssize_t n = send(sock->fd, &data[sent], len - sent, 0);
        if (n > 0) {
            sent += (size_t)n;
        } else if (n == 0 || errno != EINTR) {
            return (n == 0) ? -ECONNRESET : -errno;
        }
    }
    return (int)sent;
}

int sys_tcp_receive(sys_tcp_t *sock, uint8_t *buf, size_t max_len)
{
    if (sock == NULL || sock->fd < 0) {
        return -ENOTCONN;
    }
    ssize_t n = recv(sock->fd, buf, max_len, MSG_DONTWAIT);
    if (n > 0) {
        return (int)n;
    }
    if (n == 0) {
        return -ECONNRESET;
    }
    return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -errno;
}
