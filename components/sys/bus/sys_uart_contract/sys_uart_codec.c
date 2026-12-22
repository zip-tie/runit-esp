/**
 * @file sys_uart_codec.c
 * @brief The UART line codec (sys_uart_codec.h): CRC16 and COBS framing of a FRAMED line.
 */

#include "sys_uart_codec.h"

/**
 * @brief CRC16-CCITT (poly 0x1021, init 0xFFFF, no reflection, no final xor) of a byte run.
 * @param data The bytes
 * @param len  Their count
 * @return The CRC
 */
static uint16_t crc16(const uint8_t* data, uint32_t len) {
  uint16_t crc = 0xFFFFu;
  for (uint32_t i = 0; i < len; i++) {
    crc ^= (uint16_t)data[i] << 8;
    for (int b = 0; b < 8; b++) {
      crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
    }
  }
  return crc;
}

/** @brief A COBS encoding being written: the block that is open, and where the next byte goes. */
typedef struct {
  uint8_t* out;
  uint32_t pos;      /**< Where the next byte goes */
  uint32_t code_at;  /**< The open block's code byte, written when it closes */
  uint8_t code;      /**< Its value so far: the block's bytes and one */
} cobs_t;

/** @brief Closes the open block and opens the next one. */
static void cobs_close(cobs_t* c) {
  c->out[c->code_at] = c->code;
  c->code_at = c->pos++;
  c->code = 1;
}

/**
 * @brief Adds a run of bytes to a COBS encoding (the 0x00s are removed; the caller adds the frame's 0x00s).
 * @param[in,out] c   The encoding
 * @param[in]     in  The bytes
 * @param[in]     len Their count
 */
static void cobs_add(cobs_t* c, const uint8_t* in, uint32_t len) {
  for (uint32_t i = 0; i < len; i++) {
    if (in[i] != 0) {
      c->out[c->pos++] = in[i];
      c->code++;
    }
    if (in[i] == 0 || c->code == 0xFFu) {
      cobs_close(c);
    }
  }
}

/**
 * @brief COBS-decodes a run of bytes in place.
 * @param[in,out] buf The encoded bytes; the decoded ones are written at its start
 * @param[in]     len Their count
 * @return The decoded size, or 0 for a malformed code byte or a block running past `len`
 */
static uint32_t cobs_decode(uint8_t* buf, uint32_t len) {
  uint32_t pos = 0;
  uint32_t i = 0;
  while (i < len) {
    const uint8_t code = buf[i++];
    if (code == 0 || i + code - 1u > len) {
      return 0;
    }
    for (uint8_t k = 1; k < code; k++) {
      buf[pos++] = buf[i++];
    }
    if (code != 0xFFu && i < len) {
      buf[pos++] = 0;
    }
  }
  return pos;
}

// The first 0x00 ends what came before the frame: a line of text, or a frame cut short.
uint32_t sys_uart_frame(cmd_in_t frame, uint8_t* line) {
  const uint16_t crc = crc16(frame.data, frame.len);
  const uint8_t tail[SYS_UART_CRC_BYTES] = {(uint8_t)crc, (uint8_t)(crc >> 8)};
  cobs_t c = {.out = line, .pos = 2, .code_at = 1, .code = 1};
  line[0] = 0;
  cobs_add(&c, frame.data, frame.len);
  cobs_add(&c, tail, sizeof(tail));
  line[c.code_at] = c.code;
  line[c.pos] = 0;
  return c.pos + 1u;
}

uint32_t sys_uart_unframe(uint8_t* buf, uint32_t len) {
  const uint32_t n = cobs_decode(buf, len);
  if (n <= SYS_UART_CRC_BYTES || n - SYS_UART_CRC_BYTES > CMD_FRAME_MAX) {
    return 0;
  }
  const uint32_t m = n - SYS_UART_CRC_BYTES;
  return crc16(buf, m) == (uint16_t)(buf[m] | (buf[m + 1u] << 8)) ? m : 0;
}
