/**
 * @file fake_broker.c
 * @brief An MQTT broker behind lwIP's sockets (fake_broker.h). The client hands each packet to one send, so a send is
 *        a packet here.
 */
#include "fake_broker.h"

#include <string.h>

#include "host_test.h"
#include "lwip/netdb.h"

#define PACKET_CONNECT   0x10
#define PACKET_PUBLISH   0x30
#define PACKET_SUBSCRIBE 0x82

fake_broker_t g_broker;

/** @brief Adds an answer for the board to read. */
static void answer(const uint8_t* data, uint32_t len) {
  if (g_broker.answer_len + len > sizeof g_broker.answer) {
    host_fail("fake_broker: the board does not read its answers");
  }
  memcpy(g_broker.answer + g_broker.answer_len, data, len);
  g_broker.answer_len += len;
}

/** @brief Keeps a PUBLISH: `body` is the topic's length (2 bytes, high first), the topic, the payload (QoS 0). */
static void publish(const uint8_t* body, uint32_t len) {
  const uint32_t topic_len = ((uint32_t)body[0] << 8) | body[1];
  const uint32_t data_len = len - 2u - topic_len;
  if (g_broker.count == FAKE_BROKER_MSGS || topic_len >= sizeof g_broker.msgs[0].topic ||
      data_len > FAKE_BROKER_BYTES) {
    host_fail("fake_broker: no room for a message (topic %u, payload %u)", (unsigned)topic_len, (unsigned)data_len);
  }
  fake_broker_msg_t* m = &g_broker.msgs[g_broker.count++];
  memcpy(m->topic, body + 2, topic_len);
  m->topic[topic_len] = '\0';
  memcpy(m->data, body + 2 + topic_len, data_len);
  m->len = data_len;

  void (*hook)(void) = g_broker.on_publish;
  g_broker.on_publish = NULL;
  if (hook != NULL) {
    hook();
  }
}

/** @brief Keeps a CONNECT's client ID: `body` is 10 bytes, the ID's length (2 bytes, high first), the ID. */
static void connected(const uint8_t* body) {
  const uint32_t id_len = ((uint32_t)body[10] << 8) | body[11];
  if (id_len >= sizeof g_broker.client_id) {
    host_fail("fake_broker: no room for a client ID of %u bytes", (unsigned)id_len);
  }
  memcpy(g_broker.client_id, body + 12, id_len);
  g_broker.client_id[id_len] = '\0';
}

ssize_t fake_send(int fd, const void* buf, size_t len, int flags) {
  (void)fd, (void)flags;
  if (g_broker.refuses) {
    errno = ECONNRESET;
    return -1;
  }
  const uint8_t* packet = buf;
  uint32_t body_len = 0;
  uint32_t at = 1;
  uint32_t shift = 0;
  do { /* the remaining length: 7 bits a byte, low first */
    body_len |= (uint32_t)(packet[at] & 0x7F) << shift;
    shift += 7;
  } while (packet[at++] & 0x80);
  if (at + body_len != len) {
    host_fail("fake_broker: a send of %u bytes is not one packet", (unsigned)len);
  }
  if (packet[0] == PACKET_CONNECT) {
    connected(packet + at);
    answer((const uint8_t[]){0x20, 0x02, 0x00, 0x00}, 4); /* CONNACK: accepted */
  } else if (packet[0] == PACKET_SUBSCRIBE) {
    answer((const uint8_t[]){0x90, 0x03, packet[at], packet[at + 1], 0x01}, 5); /* SUBACK: QoS 1 */
  } else if (packet[0] == PACKET_PUBLISH) {
    publish(packet + at, body_len);
  }
  return (ssize_t)len;
}

ssize_t fake_recv(int fd, void* buf, size_t len, int flags) {
  (void)fd, (void)flags;
  if (g_broker.answer_len == 0) {
    errno = EWOULDBLOCK;
    return -1;
  }
  const uint32_t n = g_broker.answer_len < len ? g_broker.answer_len : (uint32_t)len;
  memcpy(buf, g_broker.answer, n);
  g_broker.answer_len -= n;
  memmove(g_broker.answer, g_broker.answer + n, g_broker.answer_len);
  return (ssize_t)n;
}

int fake_getaddrinfo(const char* node, const char* service, const struct addrinfo* hints, struct addrinfo** res) {
  (void)node, (void)service, (void)hints;
  static struct sockaddr s_addr = {.sa_family = AF_INET};
  static struct addrinfo s_info = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM, .ai_protocol = IPPROTO_TCP,
                                   .ai_addrlen = sizeof s_addr, .ai_addr = &s_addr};
  *res = &s_info;
  return 0;
}

void fake_freeaddrinfo(struct addrinfo* res) {
  (void)res;
}

int fake_socket(int domain, int type, int protocol) {
  (void)domain, (void)type, (void)protocol;
  return 10;
}

int fake_fcntl(int fd, int cmd, ...) {
  (void)fd, (void)cmd;
  return 0;
}

int fake_connect(int fd, const struct sockaddr* addr, socklen_t len) {
  (void)fd, (void)addr, (void)len;
  g_broker.tries++;
  void (*hook)(void) = g_broker.on_try;
  g_broker.on_try = NULL;
  if (hook != NULL) {
    hook();
  }
  if (g_broker.unreachable) {
    errno = ECONNREFUSED;
    return -1;
  }
  return 0;
}

int fake_select(int nfds, fd_set* rfds, fd_set* wfds, fd_set* efds, struct timeval* tv) {
  (void)nfds, (void)rfds, (void)wfds, (void)efds, (void)tv;
  return 1;
}

int fake_getsockopt(int fd, int level, int optname, void* optval, socklen_t* optlen) {
  (void)fd, (void)level, (void)optname, (void)optlen;
  *(int*)optval = 0;
  return 0;
}

int fake_setsockopt(int fd, int level, int optname, const void* optval, socklen_t optlen) {
  (void)fd, (void)level, (void)optname, (void)optval, (void)optlen;
  return 0;
}

int fake_shutdown(int fd, int how) {
  (void)fd, (void)how;
  g_broker.answer_len = 0; /* what was not read goes with the connection */
  return 0;
}

int fake_close(int fd) {
  (void)fd;
  return 0;
}
