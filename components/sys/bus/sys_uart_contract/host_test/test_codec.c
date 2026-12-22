/**
 * @file test_codec.c
 * @brief Host tests of sys_uart_codec (sys_uart_codec.c): COBS + CRC16-CCITT framing/unframing, edge lengths and
 *        corrupt/malformed rejections.
 */
#include <string.h>

#include "sys_uart_codec.h"

#include "host_test.h"

static uint8_t s_line[SYS_UART_LINE_MAX];

static void roundtrip_framed(const uint8_t* payload, uint32_t len) {
  const uint32_t wire_len = sys_uart_frame((cmd_in_t){payload, len}, s_line);
  TEST_ASSERT_GREATER_THAN_UINT32(3, wire_len);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(sizeof s_line, wire_len);
  TEST_ASSERT_EQUAL_UINT8(0x00, s_line[0]);
  TEST_ASSERT_EQUAL_UINT8(0x00, s_line[wire_len - 1u]);
  for (uint32_t i = 1; i < wire_len - 1u; i++) {
    TEST_ASSERT_NOT_EQUAL_UINT8(0x00, s_line[i]);
  }

  uint8_t work[sizeof s_line];
  memcpy(work, s_line + 1, wire_len - 2u);
  const uint32_t dec_len = sys_uart_unframe(work, wire_len - 2u);
  TEST_ASSERT_EQUAL_UINT32(len, dec_len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(payload, work, len);
}

void test_cobs_and_crc_roundtrip_edge_cases(void) {
  /* Known CRC16-CCITT (poly 0x1021, init 0xFFFF) vector: "123456789" -> 0x29B1 (LE: 0xB1, 0x29). */
  const uint8_t vec[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  const uint8_t want_wire[] = {0x00, 0x0C, '1', '2', '3', '4', '5', '6', '7', '8', '9', 0xB1, 0x29, 0x00};
  TEST_ASSERT_EQUAL_UINT32(sizeof want_wire, sys_uart_frame((cmd_in_t){vec, sizeof vec}, s_line));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want_wire, s_line, sizeof want_wire);

  const uint8_t single_zero[] = {0x00};
  roundtrip_framed(single_zero, sizeof single_zero);

  const uint8_t single_nz[] = {0x42};
  roundtrip_framed(single_nz, sizeof single_nz);

  uint8_t all_zeros[32] = {0};
  roundtrip_framed(all_zeros, sizeof all_zeros);

  uint8_t no_zeros_254[254];
  memset(no_zeros_254, 0xA5, sizeof no_zeros_254);
  roundtrip_framed(no_zeros_254, sizeof no_zeros_254);

  uint8_t no_zeros_255[255];
  memset(no_zeros_255, 0x5A, sizeof no_zeros_255);
  roundtrip_framed(no_zeros_255, sizeof no_zeros_255);

  uint8_t max_frame[CMD_FRAME_MAX];
  for (uint32_t i = 0; i < CMD_FRAME_MAX; i++) {
    max_frame[i] = (uint8_t)((i % 17 == 0) ? 0 : (i * 37u + 1u));
  }
  roundtrip_framed(max_frame, sizeof max_frame);

  /* The most bytes a frame takes: none of them is 0. */
  memset(max_frame, 0x33, sizeof max_frame);
  roundtrip_framed(max_frame, sizeof max_frame);
}

void test_unframe_rejects_corrupt_crc_bad_cobs_and_oversize(void) {
  const uint8_t msg[] = {0x01, 0x02, 0x00, 0x03, 0x04};
  const uint32_t wire_len = sys_uart_frame((cmd_in_t){msg, sizeof msg}, s_line);
  const uint32_t body_len = wire_len - 2u;

  /* Flip a payload bit -> CRC mismatch. */
  uint8_t bad_crc[64];
  memcpy(bad_crc, s_line + 1, body_len);
  bad_crc[1] ^= 0x01u;
  TEST_ASSERT_EQUAL_UINT32(0, sys_uart_unframe(bad_crc, body_len));

  /* Flip high byte of CRC -> CRC mismatch. */
  memcpy(bad_crc, s_line + 1, body_len);
  bad_crc[body_len - 1u] ^= 0x01u;
  TEST_ASSERT_EQUAL_UINT32(0, sys_uart_unframe(bad_crc, body_len));

  /* Truncated frame -> rejected. */
  uint8_t cut[64];
  memcpy(cut, s_line + 1, body_len);
  TEST_ASSERT_EQUAL_UINT32(0, sys_uart_unframe(cut, body_len - 1u));

  /* Embedded zero -> invalid COBS. */
  uint8_t z[4] = {0x02, 0x00, 0x01, 0x01};
  TEST_ASSERT_EQUAL_UINT32(0, sys_uart_unframe(z, sizeof z));

  /* Empty or too short for CRC (decoded len <= 2). */
  uint8_t tiny[3] = {0x03, 0x11, 0x22};
  TEST_ASSERT_EQUAL_UINT32(0, sys_uart_unframe(tiny, 0));
  TEST_ASSERT_EQUAL_UINT32(0, sys_uart_unframe(tiny, sizeof tiny));

  /* Over CMD_FRAME_MAX bytes after COBS decode -> rejected. */
  uint8_t over[CMD_FRAME_MAX + 16];
  uint32_t pos = 0;
  uint32_t left = CMD_FRAME_MAX + 1u + SYS_UART_CRC_BYTES;
  while (left > 0) {
    const uint32_t chunk = left > 254u ? 254u : left;
    over[pos++] = (uint8_t)(chunk + 1u);
    memset(over + pos, 0x33, chunk);
    pos += chunk;
    left -= chunk;
  }
  TEST_ASSERT_EQUAL_UINT32(0, sys_uart_unframe(over, pos));
}
