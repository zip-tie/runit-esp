/**
 * @file link_frame.c
 * @brief The framing of a link (link_frame.h): the header byte of a packet, and COBS with a CRC16 on a stream.
 */

#include "link_frame.h"

#include <string.h>

#include "crc.h"

/* ----------------------------------------------------------------------------
 * A stream's code: 00 cobs([frame][crc16 LE]) 00
 * ------------------------------------------------------------------------- */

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

/**
 * @brief A frame as it goes on a stream. The first 0x00 ends what came before it: a line of text, or a frame cut short.
 * @param[in]  frame The frame
 * @param[out] line  Its bytes on the stream, room for LINK_FRAME_LINE_BYTES of its length
 * @return Their count
 */
static uint32_t encode(cmd_in_t frame, uint8_t* line) {
  const uint16_t crc = crc16_ccitt(frame.data, frame.len);
  const uint8_t tail[LINK_FRAME_CRC_BYTES] = {(uint8_t)crc, (uint8_t)(crc >> 8)};
  cobs_t c = {.out = line, .pos = 2, .code_at = 1, .code = 1};
  line[0] = 0;
  cobs_add(&c, frame.data, frame.len);
  cobs_add(&c, tail, sizeof(tail));
  line[c.code_at] = c.code;
  line[c.pos] = 0;
  return c.pos + 1u;
}

/**
 * @brief The bytes between two 0x00 of a stream, decoded in place, the CRC checked.
 * @param[in,out] buf The bytes; the frame is written at its start
 * @param[in]     len Their count
 * @return The frame's bytes, or 0 when they are no frame
 */
static uint32_t decode(uint8_t* buf, uint32_t len) {
  const uint32_t n = cobs_decode(buf, len);
  if (n <= LINK_FRAME_CRC_BYTES || n - LINK_FRAME_CRC_BYTES > CMD_FRAME_MAX) {
    return 0;
  }
  const uint32_t m = n - LINK_FRAME_CRC_BYTES;
  return crc16_ccitt(buf, m) == (uint16_t)(buf[m] | (buf[m + 1u] << 8)) ? m : 0;
}

/* ----------------------------------------------------------------------------
 * Out
 * ------------------------------------------------------------------------- */

uint32_t link_frame_next(link_frame_tx_t* tx, uint8_t* out, uint32_t room) {
  const uint32_t left = tx->frame.len - tx->done;
  const uint32_t head = tx->kind == LINK_FRAME_PACKET ? 1u : 0u;
  if (left == 0 || room <= head) {
    return 0;
  }
  if (tx->kind == LINK_FRAME_STREAM) {
    if (room < LINK_FRAME_LINE_BYTES(tx->frame.len)) {
      return 0;
    }
    tx->done = tx->frame.len;
    return encode(tx->frame, out);
  }
  const uint32_t n = left < room - head ? left : room - head;
  if (head > 0) {
    out[0] = (uint8_t)((tx->done == 0 ? LINK_PACKET_FIRST : 0u) | (n == left ? LINK_PACKET_LAST : 0u) |
                       (tx->count & LINK_PACKET_COUNT_MASK));
  }
  memcpy(out + head, tx->frame.data + tx->done, n);
  tx->done += n;
  tx->count++;
  return head + n;
}

/* ----------------------------------------------------------------------------
 * In
 * ------------------------------------------------------------------------- */

// A packet says whether a frame starts with it; a stream's first bytes may be a frame's.
void link_frame_rx_init(link_frame_rx_t* rx, link_frame_e kind, uint8_t* buf, uint32_t cap) {
  *rx = (link_frame_rx_t){.buf = buf, .cap = cap, .kind = (uint8_t)kind, .skip = kind == LINK_FRAME_PACKET};
}

void link_frame_rx_skip(link_frame_rx_t* rx) {
  rx->fill = 0;
  rx->skip = true;
}

/**
 * @brief One packet: added to the frame it belongs to.
 * @param[in,out] rx   The way in
 * @param[in]     data The packet, its header byte first
 * @param[in]     len  Its bytes, 1 or more
 * @return What it came to
 */
static link_frame_got_e rx_packet(link_frame_rx_t* rx, const uint8_t* data, uint32_t len) {
  const uint8_t hdr = data[0];
  const uint32_t n = len - 1u;
  if (hdr & LINK_PACKET_FIRST) {
    rx->fill = 0;
    rx->expected = 0;
    rx->skip = false;
  }
  if (rx->skip || (hdr & LINK_PACKET_COUNT_MASK) != rx->expected) {
    rx->skip = true;
    return LINK_FRAME_LOST;
  }
  rx->len = rx->fill + n;
  if (rx->len > rx->cap) {
    rx->skip = true;
    return LINK_FRAME_TOO_LONG;
  }
  memcpy(rx->buf + rx->fill, data + 1, n);
  rx->fill = rx->len;
  rx->expected = (uint8_t)((rx->expected + 1u) & LINK_PACKET_COUNT_MASK);
  rx->skip = (hdr & LINK_PACKET_LAST) != 0;  // the frame is over: the next one has its own first packet
  return rx->skip && rx->len > 0 ? LINK_FRAME_READY : LINK_FRAME_MORE;
}

/**
 * @brief A run of a stream's bytes, up to the end of the next frame in it.
 * @param[in,out] rx The way in
 * @param[in,out] in The bytes; those used are taken off its start
 * @return LINK_FRAME_READY, or LINK_FRAME_MORE with `in` used up
 */
static link_frame_got_e rx_stream(link_frame_rx_t* rx, cmd_in_t* in) {
  while (in->len > 0) {
    const uint8_t b = *in->data++;
    in->len--;
    if (b == 0) {
      rx->len = rx->skip ? 0 : decode(rx->buf, rx->fill);
      rx->fill = 0;
      rx->skip = false;
      if (rx->len > 0) {
        return LINK_FRAME_READY;
      }
    } else if (rx->fill < rx->cap) {
      rx->buf[rx->fill++] = b;
    } else {
      rx->skip = true;  // longer than any frame
    }
  }
  return LINK_FRAME_MORE;
}

link_frame_got_e link_frame_rx(link_frame_rx_t* rx, cmd_in_t* in) {
  if (rx->kind == LINK_FRAME_STREAM) {
    return rx_stream(rx, in);
  }
  const cmd_in_t packet = *in;
  *in = (cmd_in_t){0};
  return packet.len > 0 ? rx_packet(rx, packet.data, packet.len) : LINK_FRAME_MORE;
}
