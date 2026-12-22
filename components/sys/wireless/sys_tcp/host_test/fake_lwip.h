/**
 * @file fake_lwip.h
 * @brief Controls and spies for the fake lwIP socket layer in sys_tcp host tests.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  int gai_rc;
  int gai_count;
  int next_fd;
  int connect_rc[4];
  int connect_errno[4];
  int connect_calls;
  int select_rc;
  int select_errno;
  int so_error;
  int getsockopt_rc;
  int setsockopt_calls;
  int nodelay_set;
  int keepalive_set;
  int sndtimeo_ms;
  int shutdown_calls;
  int close_calls;
  int freeaddrinfo_calls;

  int send_steps[8];
  int send_errno[8];
  int send_step_idx;
  uint8_t sent_buf[64];
  size_t sent_len;

  uint8_t recv_buf[64];
  size_t recv_len;
  int recv_rc;
  int recv_errno;
  int recv_last_flags;
} fake_lwip_t;

extern fake_lwip_t g_lwip;

void fake_lwip_reset(void);
