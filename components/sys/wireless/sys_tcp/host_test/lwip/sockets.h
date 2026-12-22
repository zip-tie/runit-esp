/**
 * @file sockets.h
 * @brief Fake lwIP sockets header for sys_tcp host tests.
 */
#pragma once

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/time.h>
#include <sys/types.h>

typedef uint32_t socklen_t;

struct sockaddr {
  uint16_t sa_family;
  char sa_data[14];
};

#define AF_INET       2
#define SOCK_STREAM   1
#define IPPROTO_TCP   6
#define SOL_SOCKET    1
#define SO_ERROR      4
#define SO_KEEPALIVE  9
#define SO_SNDTIMEO   21
#define TCP_NODELAY   1
#define SHUT_RDWR     2
#define MSG_DONTWAIT  0x40

#ifndef F_GETFL
#define F_GETFL 3
#endif
#ifndef F_SETFL
#define F_SETFL 4
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0x800
#endif

#ifndef EINPROGRESS
#define EINPROGRESS 115
#endif
#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif
#ifndef EHOSTUNREACH
#define EHOSTUNREACH 113
#endif
#ifndef ENOTCONN
#define ENOTCONN 107
#endif
#ifndef ECONNRESET
#define ECONNRESET 104
#endif
#ifndef EWOULDBLOCK
#define EWOULDBLOCK EAGAIN
#endif

typedef struct {
  uint32_t bits;
} fake_fd_set_t;

#define fd_set          fake_fd_set_t
#define FD_ZERO(s)      ((s)->bits = 0u)
#define FD_SET(fd, s)   ((s)->bits |= (1u << ((fd) & 31)))
#define FD_ISSET(fd, s) (((s)->bits & (1u << ((fd) & 31))) != 0u)

int fake_socket(int domain, int type, int protocol);
int fake_fcntl(int fd, int cmd, ...);
int fake_connect(int fd, const struct sockaddr* addr, socklen_t len);
int fake_select(int nfds, fd_set* rfds, fd_set* wfds, fd_set* efds, struct timeval* tv);
int fake_getsockopt(int fd, int level, int optname, void* optval, socklen_t* optlen);
int fake_setsockopt(int fd, int level, int optname, const void* optval, socklen_t optlen);
ssize_t fake_send(int fd, const void* buf, size_t len, int flags);
ssize_t fake_recv(int fd, void* buf, size_t len, int flags);
int fake_shutdown(int fd, int how);
int fake_close(int fd);

#define socket     fake_socket
#define fcntl      fake_fcntl
#define connect    fake_connect
#define select     fake_select
#define getsockopt fake_getsockopt
#define setsockopt fake_setsockopt
#define send       fake_send
#define recv       fake_recv
#define shutdown   fake_shutdown
#define close      fake_close
