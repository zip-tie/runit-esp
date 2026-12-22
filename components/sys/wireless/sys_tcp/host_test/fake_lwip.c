/**
 * @file fake_lwip.c
 * @brief Fake lwIP socket and DNS implementation for sys_tcp host tests.
 */
#include <stdarg.h>
#include <string.h>

#include "fake_lwip.h"
#include "lwip/netdb.h"

fake_lwip_t g_lwip;

static struct sockaddr s_addrs[4];
static struct addrinfo s_ais[4];

void fake_lwip_reset(void) {
  memset(&g_lwip, 0, sizeof g_lwip);
  g_lwip.gai_count = 1;
  g_lwip.next_fd = 10;
  g_lwip.select_rc = 1;
}

int fake_getaddrinfo(const char* node, const char* service, const struct addrinfo* hints, struct addrinfo** res) {
  (void)node, (void)service, (void)hints;
  if (g_lwip.gai_rc != 0 || g_lwip.gai_count <= 0) {
    *res = NULL;
    return g_lwip.gai_rc != 0 ? g_lwip.gai_rc : -1;
  }
  const int n = g_lwip.gai_count > 4 ? 4 : g_lwip.gai_count;
  for (int i = 0; i < n; i++) {
    s_addrs[i] = (struct sockaddr){.sa_family = AF_INET};
    s_ais[i] = (struct addrinfo){
        .ai_family = AF_INET,
        .ai_socktype = SOCK_STREAM,
        .ai_protocol = IPPROTO_TCP,
        .ai_addrlen = sizeof s_addrs[i],
        .ai_addr = &s_addrs[i],
        .ai_next = (i + 1 < n) ? &s_ais[i + 1] : NULL,
    };
  }
  *res = &s_ais[0];
  return 0;
}

void fake_freeaddrinfo(struct addrinfo* res) {
  (void)res;
  g_lwip.freeaddrinfo_calls++;
}

int fake_socket(int domain, int type, int protocol) {
  (void)domain, (void)type, (void)protocol;
  return g_lwip.next_fd++;
}

int fake_fcntl(int fd, int cmd, ...) {
  (void)fd;
  va_list ap;
  va_start(ap, cmd);
  (void)va_arg(ap, int);
  va_end(ap);
  return 0;
}

int fake_connect(int fd, const struct sockaddr* addr, socklen_t len) {
  (void)fd, (void)addr, (void)len;
  const int idx = g_lwip.connect_calls < 4 ? g_lwip.connect_calls : 3;
  g_lwip.connect_calls++;
  if (g_lwip.connect_rc[idx] < 0) {
    errno = g_lwip.connect_errno[idx];
  }
  return g_lwip.connect_rc[idx];
}

int fake_select(int nfds, fd_set* rfds, fd_set* wfds, fd_set* efds, struct timeval* tv) {
  (void)nfds, (void)rfds, (void)wfds, (void)efds, (void)tv;
  if (g_lwip.select_rc < 0) {
    errno = g_lwip.select_errno;
  }
  return g_lwip.select_rc;
}

int fake_getsockopt(int fd, int level, int optname, void* optval, socklen_t* optlen) {
  (void)fd, (void)level, (void)optname, (void)optlen;
  if (g_lwip.getsockopt_rc < 0) {
    errno = EIO;
    return -1;
  }
  *(int*)optval = g_lwip.so_error;
  return 0;
}

int fake_setsockopt(int fd, int level, int optname, const void* optval, socklen_t optlen) {
  (void)fd, (void)optlen;
  g_lwip.setsockopt_calls++;
  if (level == IPPROTO_TCP && optname == TCP_NODELAY) {
    g_lwip.nodelay_set = *(const int*)optval;
  } else if (level == SOL_SOCKET && optname == SO_KEEPALIVE) {
    g_lwip.keepalive_set = *(const int*)optval;
  } else if (level == SOL_SOCKET && optname == SO_SNDTIMEO) {
    const struct timeval* tv = optval;
    g_lwip.sndtimeo_ms = (int)(tv->tv_sec * 1000 + tv->tv_usec / 1000);
  }
  return 0;
}

ssize_t fake_send(int fd, const void* buf, size_t len, int flags) {
  (void)fd, (void)flags;
  const int idx = g_lwip.send_step_idx < 8 ? g_lwip.send_step_idx++ : 7;
  const int step = g_lwip.send_steps[idx];
  if (step < 0) {
    errno = g_lwip.send_errno[idx];
    return -1;
  }
  if (step == 0) {
    return 0;
  }
  const size_t n = (size_t)step < len ? (size_t)step : len;
  if (g_lwip.sent_len + n <= sizeof g_lwip.sent_buf) {
    memcpy(g_lwip.sent_buf + g_lwip.sent_len, buf, n);
  }
  g_lwip.sent_len += n;
  return (ssize_t)n;
}

ssize_t fake_recv(int fd, void* buf, size_t len, int flags) {
  (void)fd;
  g_lwip.recv_last_flags = flags;
  if (g_lwip.recv_rc < 0) {
    errno = g_lwip.recv_errno;
    return -1;
  }
  if (g_lwip.recv_len == 0) {
    return 0;
  }
  const size_t n = g_lwip.recv_len < len ? g_lwip.recv_len : len;
  memcpy(buf, g_lwip.recv_buf, n);
  return (ssize_t)n;
}

int fake_shutdown(int fd, int how) {
  (void)fd, (void)how;
  g_lwip.shutdown_calls++;
  return 0;
}

int fake_close(int fd) {
  (void)fd;
  g_lwip.close_calls++;
  return 0;
}
