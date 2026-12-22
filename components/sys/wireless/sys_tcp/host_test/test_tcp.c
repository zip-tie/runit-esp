/**
 * @file test_tcp.c
 * @brief Host tests of sys_tcp (sys_tcp.c): open validation, DNS failure, immediate and non-blocking connect,
 *        timeout and SO_ERROR handling, multi-addrinfo fallback, socket options, close, partial send and EINTR
 *        retry, and non-blocking receive semantics.
 */
#include <errno.h>
#include <string.h>

#include "fake_lwip.h"
#include "lwip/sockets.h"
#include "sys_tcp.h"

#include "host_test.h"

static void assert_tag(uint32_t want, err_h e) {
  TEST_ASSERT_NOT_NULL_MESSAGE(e, "expected error");
  TEST_ASSERT_EQUAL_HEX32(want, err_tag(e));
  err_free(e);
}

void setUp(void) {
  fake_lwip_reset();
}

void test_open_validation_resolve_and_connect_paths(void) {
  sys_tcp_t s = {.fd = -1};
  assert_tag(ERR_TCP_BAD_ARG, sys_tcp_open(NULL, "broker", 1883, 1000));
  assert_tag(ERR_TCP_BAD_ARG, sys_tcp_open(&s, NULL, 1883, 1000));

  /* DNS resolution failure -> ERR_TCP_RESOLVE. */
  g_lwip.gai_rc = -2;
  assert_tag(ERR_TCP_RESOLVE, sys_tcp_open(&s, "missing", 1883, 1000));
  TEST_ASSERT_EQUAL_INT(-1, s.fd);

  /* Immediate connect succeeds, configures NODELAY/KEEPALIVE/SNDTIMEO, frees addrinfo. */
  fake_lwip_reset();
  TEST_ASSERT_NULL(sys_tcp_open(&s, "broker", 1883, 1000));
  TEST_ASSERT_EQUAL_INT(10, s.fd);
  TEST_ASSERT_EQUAL_INT(1, g_lwip.nodelay_set);
  TEST_ASSERT_EQUAL_INT(1, g_lwip.keepalive_set);
  TEST_ASSERT_EQUAL_INT(5000, g_lwip.sndtimeo_ms);
  TEST_ASSERT_EQUAL_INT(1, g_lwip.freeaddrinfo_calls);

  /* Re-opening closes the previous socket first. */
  TEST_ASSERT_NULL(sys_tcp_open(&s, "broker", 1883, 1000));
  TEST_ASSERT_EQUAL_INT(1, g_lwip.shutdown_calls);
  TEST_ASSERT_EQUAL_INT(1, g_lwip.close_calls);
  sys_tcp_close(&s);
  TEST_ASSERT_EQUAL_INT(-1, s.fd);
  sys_tcp_close(&s);
  sys_tcp_close(NULL);
  TEST_ASSERT_EQUAL_INT(2, g_lwip.close_calls);
}

void test_open_nonblocking_timeout_so_error_and_fallback(void) {
  sys_tcp_t s = {.fd = -1};

  /* EINPROGRESS + select timeout -> ERR_TCP_TIMEOUT. */
  g_lwip.connect_rc[0] = -1;
  g_lwip.connect_errno[0] = EINPROGRESS;
  g_lwip.select_rc = 0;
  err_h e = sys_tcp_open(&s, "broker", 1883, 250);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_TCP_TIMEOUT, err_tag(e));
  TEST_ASSERT_EQUAL_UINT32(250, ERR_DATA(e, ERR_TCP_TIMEOUT)->timeout_ms);
  err_free(e);
  TEST_ASSERT_EQUAL_INT(-1, s.fd);

  /* EINPROGRESS + select ready + SO_ERROR -> ERR_TCP_CONNECT. */
  fake_lwip_reset();
  g_lwip.connect_rc[0] = -1;
  g_lwip.connect_errno[0] = EINPROGRESS;
  g_lwip.select_rc = 1;
  g_lwip.so_error = ECONNRESET;
  e = sys_tcp_open(&s, "broker", 1883, 250);
  TEST_ASSERT_NOT_NULL(e);
  TEST_ASSERT_EQUAL_HEX32(ERR_TCP_CONNECT, err_tag(e));
  TEST_ASSERT_EQUAL_INT(ECONNRESET, ERR_DATA(e, ERR_TCP_CONNECT)->err_no);
  err_free(e);

  /* First addr fails, second addr connects via EINPROGRESS + SO_ERROR==0. */
  fake_lwip_reset();
  g_lwip.gai_count = 2;
  g_lwip.connect_rc[0] = -1;
  g_lwip.connect_errno[0] = EHOSTUNREACH;
  g_lwip.connect_rc[1] = -1;
  g_lwip.connect_errno[1] = EINPROGRESS;
  g_lwip.select_rc = 1;
  g_lwip.so_error = 0;
  TEST_ASSERT_NULL(sys_tcp_open(&s, "broker", 1883, 500));
  TEST_ASSERT_EQUAL_INT(2, g_lwip.connect_calls);
  TEST_ASSERT_EQUAL_INT(11, s.fd);
  sys_tcp_close(&s);
}

void test_send_and_receive_partial_eintr_eagain_and_reset(void) {
  sys_tcp_t closed = {.fd = -1};
  const uint8_t msg[5] = {1, 2, 3, 4, 5};
  uint8_t rx[8] = {0};

  TEST_ASSERT_EQUAL_INT(-ENOTCONN, sys_tcp_send(NULL, msg, sizeof msg));
  TEST_ASSERT_EQUAL_INT(-ENOTCONN, sys_tcp_send(&closed, msg, sizeof msg));
  TEST_ASSERT_EQUAL_INT(-ENOTCONN, sys_tcp_receive(NULL, rx, sizeof rx));
  TEST_ASSERT_EQUAL_INT(-ENOTCONN, sys_tcp_receive(&closed, rx, sizeof rx));

  sys_tcp_t s = {.fd = 10};

  /* Partial send (2 B), EINTR retry, then remaining 3 B. */
  g_lwip.send_steps[0] = 2;
  g_lwip.send_steps[1] = -1;
  g_lwip.send_errno[1] = EINTR;
  g_lwip.send_steps[2] = 3;
  TEST_ASSERT_EQUAL_INT(5, sys_tcp_send(&s, msg, sizeof msg));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(msg, g_lwip.sent_buf, 5);

  /* send returning 0 -> -ECONNRESET; send returning hard error -> -errno. */
  fake_lwip_reset();
  g_lwip.send_steps[0] = 0;
  TEST_ASSERT_EQUAL_INT(-ECONNRESET, sys_tcp_send(&s, msg, sizeof msg));

  fake_lwip_reset();
  g_lwip.send_steps[0] = -1;
  g_lwip.send_errno[0] = EIO;
  TEST_ASSERT_EQUAL_INT(-EIO, sys_tcp_send(&s, msg, sizeof msg));

  /* receive data, EAGAIN -> 0, peer close (0) -> -ECONNRESET, hard error -> -errno. */
  fake_lwip_reset();
  memcpy(g_lwip.recv_buf, "OK!", 3);
  g_lwip.recv_len = 3;
  TEST_ASSERT_EQUAL_INT(3, sys_tcp_receive(&s, rx, sizeof rx));
  TEST_ASSERT_EQUAL_INT(MSG_DONTWAIT, g_lwip.recv_last_flags);
  TEST_ASSERT_EQUAL_MEMORY("OK!", rx, 3);

  g_lwip.recv_rc = -1;
  g_lwip.recv_errno = EAGAIN;
  TEST_ASSERT_EQUAL_INT(0, sys_tcp_receive(&s, rx, sizeof rx));

  g_lwip.recv_rc = 0;
  g_lwip.recv_len = 0;
  TEST_ASSERT_EQUAL_INT(-ECONNRESET, sys_tcp_receive(&s, rx, sizeof rx));

  g_lwip.recv_rc = -1;
  g_lwip.recv_errno = EIO;
  TEST_ASSERT_EQUAL_INT(-EIO, sys_tcp_receive(&s, rx, sizeof rx));
}
