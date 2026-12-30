/**
 * @file dmtest.h
 * @brief What the data matrix suite's files share: probe ports, which keep what their input got, and a tearDown that
 *        unregisters them, so every test starts with an empty switch (a file is one boot). A test file calls
 *        dm_setup and dm_teardown from its own setUp and tearDown (the runner looks for those in the file).
 */
#pragma once

#include <string.h>

#include "cmd.h"
#include "data_matrix.h"
#include "errtest.h"
#include "kconfig/data_matrix.h"

#include "host_packet.h"
#include "host_test.h"

/** @brief A port and what its input got. */
typedef struct probe {
  uint32_t calls;
  data_matrix_port_t port;          /**< not first: DATA_MATRIX_OWNER must take the offset off */
  data_matrix_port_id_t from;       /**< of the last packet */
  cmd_send_flag_e flags;            /**< of the last packet */
  uint32_t len;                     /**< of the last packet */
  uint8_t data[CMD_FRAME_MAX + 8];  /**< the last packet, copied */
  const uint8_t* body;              /**< where the second part of the last packet lay */
  void (*then)(struct probe* p);    /**< what the input does after it kept the packet, NULL: nothing */
} probe_t;

/** @brief Every probe port of a test, more than the switch holds. */
static probe_t s_p[CONFIG_DATA_MATRIX_PORTS + 1];
/** @brief The probes in the order their inputs ran, by index in s_p. */
static uint8_t s_seen[64];
static uint32_t s_seen_len;

static void probe_in(data_matrix_port_t* self, data_matrix_port_id_t from, cmd_send_flag_e flags, cmd_in_t head,
                     cmd_in_t body) {
  uint8_t data[HOST_PACKET_MAX];
  const uint32_t len = host_packet_join(data, head, body);
  probe_t* p = DATA_MATRIX_OWNER(self, probe_t, port);
  p->calls++;
  p->from = from;
  p->flags = flags;
  p->len = len;
  p->body = body.data;
  memcpy(p->data, data, len < sizeof p->data ? len : sizeof p->data);
  if (s_seen_len < sizeof s_seen) {
    s_seen[s_seen_len++] = (uint8_t)(p - s_p);
  }
  if (p->then != NULL) {
    p->then(p);
  }
}

/** @brief Port i's name: a provider's, 0x0100 + i. */
static inline data_matrix_port_id_t pid(uint32_t i) {
  return DATA_MATRIX_PORT(DATA_MATRIX_PORT_PROVIDER, i);
}

/** @brief Registers probe i under name `id`; the test fails when the switch refuses it. */
static inline data_matrix_port_t* reg_as(uint32_t i, data_matrix_port_id_t id) {
  s_p[i].port.id = id;
  TEST_ASSERT_NULL(data_matrix_register(&s_p[i].port));
  return &s_p[i].port;
}

/** @brief Registers probe i under its own name pid(i). */
static inline data_matrix_port_t* reg(uint32_t i) {
  return reg_as(i, pid(i));
}

/** @brief Links the output of `from` to the input of `to`; the test fails when the switch refuses it. */
static inline void link_ok(data_matrix_port_id_t from, data_matrix_port_id_t to) {
  const data_matrix_link_t l = {.from = from, .to = to};
  TEST_ASSERT_NULL(data_matrix_connect(&l));
}

/** @brief How many probes got the last packets, by index, as a string of digits and letters ('0' + index). */
static inline const char* seen(void) {
  static char out[sizeof s_seen + 1];
  for (uint32_t i = 0; i < s_seen_len; i++) {
    out[i] = (char)('0' + s_seen[i]);
  }
  out[s_seen_len] = '\0';
  return out;
}

/** @brief Forgets what the probes got, keeps their ports. */
static inline void probes_clear(void) {
  for (uint32_t i = 0; i < sizeof s_p / sizeof s_p[0]; i++) {
    s_p[i].calls = 0;
    s_p[i].from = 0;
    s_p[i].flags = 0;
    s_p[i].len = 0;
    memset(s_p[i].data, 0, sizeof s_p[i].data);
  }
  s_seen_len = 0;
}

/** @brief A test file's setUp: fresh probes, and no link left by the test before. */
static inline void dm_setup(void) {
  for (uint32_t i = 0; i < sizeof s_p / sizeof s_p[0]; i++) {
    memset(&s_p[i], 0, sizeof s_p[i]);
    s_p[i].port = (data_matrix_port_t){.id = pid(i), .in = probe_in};
  }
  s_seen_len = 0;
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, data_matrix_links(NULL, 0), "a test before left links");
}

/** @brief A test file's tearDown: every probe unregistered, no link left, no error left unfreed. */
static inline void dm_teardown(void) {
  for (uint32_t i = 0; i < sizeof s_p / sizeof s_p[0]; i++) {
    err_free(data_matrix_unregister(&s_p[i].port)); /* not registered: ERR_BAD_ARG, freed */
  }
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, data_matrix_links(NULL, 0), "links of unregistered ports are left");
  TEST_ASSERT_EQUAL_UINT32_MESSAGE(CONFIG_ERRORS_POOL_BLOCKS, errtest_free_nodes(), "an error was not freed");
}
