/**
 * @file test_link_frame.c
 * @brief The framing of a link (link_frame.md): the bytes each kind puts on a link, and what a way in makes of them when
 *        they come whole, in other pieces, out of order, cut short or hit by noise.
 */
#include <string.h>

#include "link_frame.h"

#include "host_test.h"

#define GUARD 0xEEu

/** @brief What a way in gave for the bytes of one hear(). */
static struct {
  uint32_t frames;            /**< LINK_FRAME_READY */
  uint32_t lost;              /**< LINK_FRAME_LOST */
  uint32_t too_long;          /**< LINK_FRAME_TOO_LONG */
  uint32_t len;               /**< The last frame's bytes */
  uint8_t last[CMD_FRAME_MAX]; /**< The last frame */
} s_got;

static link_frame_rx_t s_rx;
static uint8_t s_buf[LINK_FRAME_CODE_MAX];
static uint8_t s_frame[CMD_FRAME_MAX];
static uint8_t s_line[LINK_FRAME_LINE_MAX];

void setUp(void) {
  memset(&s_got, 0, sizeof s_got);
}

void tearDown(void) {
}

static void start(link_frame_e kind) {
  link_frame_rx_init(&s_rx, kind, s_buf, kind == LINK_FRAME_PACKET ? CMD_FRAME_MAX : LINK_FRAME_CODE_MAX);
}

/** @brief Gives the way in one packet or run of bytes, and counts what it came to. */
static void hear(const uint8_t* data, uint32_t len) {
  cmd_in_t in = {data, len};
  link_frame_got_e got;
  while ((got = link_frame_rx(&s_rx, &in)) != LINK_FRAME_MORE) {
    s_got.frames += got == LINK_FRAME_READY;
    s_got.lost += got == LINK_FRAME_LOST;
    s_got.too_long += got == LINK_FRAME_TOO_LONG;
    if (got == LINK_FRAME_READY) {
      TEST_ASSERT_LESS_OR_EQUAL_UINT32(sizeof s_got.last, s_rx.len);
      s_got.len = s_rx.len;
      memcpy(s_got.last, s_rx.buf, s_rx.len);
    }
  }
  TEST_ASSERT_EQUAL_UINT32(0, in.len);
}

#define HEAR(...)                          \
  do {                                     \
    const uint8_t b_[] = {__VA_ARGS__};    \
    hear(b_, sizeof b_);                   \
  } while (0)

/** @brief A frame on a stream: its bytes in s_line, and their count. */
static uint32_t encode(const uint8_t* frame, uint32_t len) {
  link_frame_tx_t tx = {.frame = {frame, len}, .kind = LINK_FRAME_STREAM};
  const uint32_t n = link_frame_next(&tx, s_line, sizeof s_line);
  TEST_ASSERT_EQUAL_UINT32(0, link_frame_next(&tx, s_line, sizeof s_line)); /* the whole frame at once */
  return n;
}

/** @brief Fills s_frame with bytes that tell their place, a 0 among them now and then. */
static void fill_frame(void) {
  for (uint32_t i = 0; i < sizeof s_frame; i++) {
    s_frame[i] = (uint8_t)(i % 17u == 0 ? 0 : i * 37u + 1u);
  }
}

/* ---- stream ----------------------------------------------------------------------------------------------------- */

void test_stream_puts_cobs_and_crc_between_two_zeros(void) {
  /* The CRC16-CCITT (poly 0x1021, init 0xFFFF) check value of "123456789" is 0x29B1, low byte first. */
  const uint8_t want[] = {0x00, 0x0C, '1', '2', '3', '4', '5', '6', '7', '8', '9', 0xB1, 0x29, 0x00};

  TEST_ASSERT_EQUAL_UINT32(sizeof want, encode((const uint8_t*)"123456789", 9));

  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, s_line, sizeof want);
}

/** @brief A frame over a stream and back: no 0 inside its line, and no more bytes than the header says. */
static void stream_roundtrip(const uint8_t* frame, uint32_t len) {
  const uint32_t n = encode(frame, len);
  TEST_ASSERT_GREATER_THAN_UINT32(len + LINK_FRAME_CRC_BYTES + 2u, n);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(LINK_FRAME_LINE_BYTES(len), n);
  TEST_ASSERT_EQUAL_PTR(s_line + n - 1u, memchr(s_line + 1, 0, n - 1u));
  memset(&s_got, 0, sizeof s_got);

  hear(s_line, n);

  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
  TEST_ASSERT_EQUAL_UINT32(len, s_got.len);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(frame, s_got.last, len);
}

void test_stream_brings_back_frames_of_every_length(void) {
  start(LINK_FRAME_STREAM);
  static const uint8_t k_fill[] = {0x00, 0x5A}; /* the shortest and the longest encoding */

  for (uint32_t f = 0; f < sizeof k_fill; f++) {
    memset(s_frame, k_fill[f], sizeof s_frame);
    for (uint32_t len = 1; len <= CMD_FRAME_MAX; len++) {
      stream_roundtrip(s_frame, len);
    }
  }
  fill_frame();
  stream_roundtrip(s_frame, CMD_FRAME_MAX);
}

void test_stream_drops_a_frame_with_any_bit_wrong(void) {
  const uint8_t frame[] = {0x01, 0x02, 0x00, 0x03, 0x04};
  const uint32_t n = encode(frame, sizeof frame);
  start(LINK_FRAME_STREAM);

  for (uint32_t bit = 8; bit < (n - 1u) * 8u; bit++) { /* every bit between its two 0x00 */
    s_line[bit / 8u] ^= (uint8_t)(1u << (bit % 8u));
    hear(s_line, n);
    s_line[bit / 8u] ^= (uint8_t)(1u << (bit % 8u));
  }
  TEST_ASSERT_EQUAL_UINT32(0, s_got.frames);

  hear(s_line, n);
  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
}

void test_stream_drops_a_frame_cut_short_and_takes_the_next(void) {
  const uint8_t frame[] = {'h', 'e', 'l', 'l', 'o'};
  const uint32_t n = encode(frame, sizeof frame);
  start(LINK_FRAME_STREAM);

  for (uint32_t cut = 1; cut < n - 1u; cut++) {
    hear(s_line, cut);
    hear(s_line, n);
    TEST_ASSERT_EQUAL_UINT32(cut, s_got.frames);
  }
}

void test_stream_drops_what_is_too_short_or_malformed(void) {
  start(LINK_FRAME_STREAM);

  HEAR(0x00, 0x00, 0x00);             /* nothing between the zeros */
  HEAR(0x00, 0x01, 0x00);             /* no bytes */
  HEAR(0x00, 0x03, 0xFF, 0xFF, 0x00); /* a CRC of no bytes, and a right one */
  HEAR(0x00, 0x09, 0x11, 0x00);       /* a block longer than what is there */

  TEST_ASSERT_EQUAL_UINT32(0, s_got.frames);
}

void test_stream_finds_frames_in_text_however_they_are_split(void) {
  uint8_t bytes[80] = "boot: ok\r\n";
  uint32_t len = 10;
  const uint32_t n = encode((const uint8_t*)"one", 3);
  memcpy(bytes + len, s_line, n);
  len += n;
  memcpy(bytes + len, "more\n", 5);
  len += 5;
  const uint32_t m = encode((const uint8_t*)"three", 5);
  memcpy(bytes + len, s_line, m);
  len += m;

  for (uint32_t piece = 1; piece <= len; piece++) {
    memset(&s_got, 0, sizeof s_got);
    start(LINK_FRAME_STREAM);
    for (uint32_t at = 0; at < len; at += piece) {
      hear(bytes + at, len - at < piece ? len - at : piece);
    }
    TEST_ASSERT_EQUAL_UINT32(2, s_got.frames);
    TEST_ASSERT_EQUAL_UINT32(5, s_got.len);
    TEST_ASSERT_EQUAL_MEMORY("three", s_got.last, 5);
  }
}

void test_stream_stays_inside_its_buffer_and_takes_the_next_frame(void) {
  uint8_t text[1000];
  memset(text, 'x', sizeof text);
  uint8_t small[16 + 1];
  small[16] = GUARD;
  link_frame_rx_init(&s_rx, LINK_FRAME_STREAM, small, 16);

  hear(text, sizeof text);
  TEST_ASSERT_EQUAL_HEX8(GUARD, small[16]);
  hear(s_line, encode((const uint8_t*)"next", 4));

  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
  TEST_ASSERT_EQUAL_MEMORY("next", s_got.last, 4);
}

void test_stream_drops_a_right_code_of_more_than_a_frame(void) {
  /* One byte more than a frame may have, made with a right CRC: its code still fits the buffer. */
  uint8_t over[CMD_FRAME_MAX + 1u];
  uint8_t line[LINK_FRAME_LINE_BYTES(sizeof over)];
  memset(over, 0, sizeof over);
  link_frame_tx_t tx = {.frame = {over, sizeof over}, .kind = LINK_FRAME_STREAM};
  const uint32_t n = link_frame_next(&tx, line, sizeof line);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(LINK_FRAME_CODE_MAX, n - 2u);
  start(LINK_FRAME_STREAM);

  hear(line, n);

  TEST_ASSERT_EQUAL_UINT32(0, s_got.frames);
}

void test_stream_after_a_loss_waits_for_a_zero_but_a_new_one_does_not(void) {
  const uint32_t n = encode((const uint8_t*)"ab", 2);
  start(LINK_FRAME_STREAM);

  hear(s_line + 1, n - 1u); /* a peer that sends no zero before a frame */
  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);

  link_frame_rx_skip(&s_rx);
  hear(s_line + 1, n - 1u); /* the rest of what was lost, for all it knows */
  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
  hear(s_line, n);
  TEST_ASSERT_EQUAL_UINT32(2, s_got.frames);

  hear(s_line, 3);
  start(LINK_FRAME_STREAM); /* started over: the three bytes are gone */
  hear(s_line + 1, n - 1u);
  TEST_ASSERT_EQUAL_UINT32(3, s_got.frames);
}

void test_stream_without_room_for_the_line_writes_nothing(void) {
  link_frame_tx_t tx = {.frame = {s_frame, 9}, .kind = LINK_FRAME_STREAM};
  s_line[0] = GUARD;

  TEST_ASSERT_EQUAL_UINT32(0, link_frame_next(&tx, s_line, LINK_FRAME_LINE_BYTES(9) - 1u));
  TEST_ASSERT_EQUAL_HEX8(GUARD, s_line[0]);

  TEST_ASSERT_GREATER_THAN_UINT32(0, link_frame_next(&tx, s_line, LINK_FRAME_LINE_BYTES(9)));
}

/* ---- packets ---------------------------------------------------------------------------------------------------- */

void test_packets_have_first_last_and_a_counter(void) {
  link_frame_tx_t tx = {.frame = {(const uint8_t*)"ABCDE", 5}, .kind = LINK_FRAME_PACKET};
  uint8_t p[3];

  TEST_ASSERT_EQUAL_UINT32(3, link_frame_next(&tx, p, sizeof p));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]){0x40, 'A', 'B'}), p, 3);
  TEST_ASSERT_EQUAL_UINT32(3, link_frame_next(&tx, p, sizeof p));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]){0x01, 'C', 'D'}), p, 3);
  TEST_ASSERT_EQUAL_UINT32(2, link_frame_next(&tx, p, sizeof p));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]){0x82, 'E'}), p, 2);
  TEST_ASSERT_EQUAL_UINT32(0, link_frame_next(&tx, p, sizeof p));
}

void test_frame_that_fills_its_packet_is_one_packet(void) {
  link_frame_tx_t tx = {.frame = {(const uint8_t*)"AB", 2}, .kind = LINK_FRAME_PACKET};
  uint8_t p[3];

  TEST_ASSERT_EQUAL_UINT32(3, link_frame_next(&tx, p, sizeof p));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(((const uint8_t[]){0xC0, 'A', 'B'}), p, 3);
  TEST_ASSERT_EQUAL_UINT32(0, link_frame_next(&tx, p, sizeof p));
}

void test_packets_of_every_size_bring_back_the_longest_frame(void) {
  fill_frame();
  start(LINK_FRAME_PACKET);
  uint8_t p[CMD_FRAME_MAX + 2u];

  for (uint32_t room = 2; room <= CMD_FRAME_MAX + 1u; room++) { /* from 512 packets of 2 bytes to one */
    memset(&s_got, 0, sizeof s_got);
    link_frame_tx_t tx = {.frame = {s_frame, sizeof s_frame}, .kind = LINK_FRAME_PACKET};
    uint32_t n;
    p[room] = GUARD;
    while ((n = link_frame_next(&tx, p, room)) > 0) {
      TEST_ASSERT_LESS_OR_EQUAL_UINT32(room, n);
      hear(p, n);
    }
    TEST_ASSERT_EQUAL_HEX8(GUARD, p[room]);
    TEST_ASSERT_EQUAL_UINT32(0, s_got.lost);
    TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
    TEST_ASSERT_EQUAL_UINT32(sizeof s_frame, s_got.len);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(s_frame, s_got.last, sizeof s_frame);
  }
}

void test_room_may_change_between_packets(void) {
  link_frame_tx_t tx = {.frame = {(const uint8_t*)"ABCDEFG", 7}, .kind = LINK_FRAME_PACKET};
  uint8_t p[8];
  start(LINK_FRAME_PACKET);

  hear(p, link_frame_next(&tx, p, 3));
  hear(p, link_frame_next(&tx, p, 5));
  hear(p, link_frame_next(&tx, p, 2));

  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
  TEST_ASSERT_EQUAL_UINT32(7, s_got.len);
  TEST_ASSERT_EQUAL_MEMORY("ABCDEFG", s_got.last, 7);
}

void test_packet_with_room_for_its_header_alone_is_not_made(void) {
  link_frame_tx_t tx = {.frame = {(const uint8_t*)"A", 1}, .kind = LINK_FRAME_PACKET};
  uint8_t p[2] = {GUARD, GUARD};

  TEST_ASSERT_EQUAL_UINT32(0, link_frame_next(&tx, p, 0));
  TEST_ASSERT_EQUAL_UINT32(0, link_frame_next(&tx, p, 1));
  TEST_ASSERT_EQUAL_HEX8(GUARD, p[0]);
  TEST_ASSERT_EQUAL_UINT32(2, link_frame_next(&tx, p, 2));
}

void test_missing_packet_drops_its_frame_up_to_the_next_first(void) {
  start(LINK_FRAME_PACKET);

  HEAR(0x40, 'A');
  HEAR(0x02, 'C'); /* packet 1 did not come */
  TEST_ASSERT_EQUAL_UINT32(1, s_got.lost);
  TEST_ASSERT_EQUAL_UINT8(1, s_rx.expected);
  HEAR(0x01, 'B'); /* the one expected, too late */
  HEAR(0x83, 'D');
  TEST_ASSERT_EQUAL_UINT32(3, s_got.lost);
  TEST_ASSERT_EQUAL_UINT32(0, s_got.frames);

  HEAR(0xC0, 'H', 'i');
  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
  TEST_ASSERT_EQUAL_UINT32(2, s_got.len);
  TEST_ASSERT_EQUAL_MEMORY("Hi", s_got.last, 2);
}

void test_packet_outside_a_frame_is_lost(void) {
  start(LINK_FRAME_PACKET);

  HEAR(0x00, 'A'); /* before any frame, with the counter of a first one */
  TEST_ASSERT_EQUAL_UINT32(1, s_got.lost);
  HEAR(0x80, 'A');
  TEST_ASSERT_EQUAL_UINT32(2, s_got.lost);
  HEAR(0xC0, 'A');
  HEAR(0x81, 'B'); /* after a frame that has ended */
  TEST_ASSERT_EQUAL_UINT32(3, s_got.lost);
  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
  HEAR(0x41, 'C'); /* a first one that is not number 0 */
  TEST_ASSERT_EQUAL_UINT32(4, s_got.lost);
}

void test_first_packet_starts_over_and_a_loss_ends_the_frame(void) {
  start(LINK_FRAME_PACKET);

  HEAR(0x40, 'x', 'y');
  HEAR(0x40, 'A');
  HEAR(0x81, 'B');
  TEST_ASSERT_EQUAL_UINT32(0, s_got.lost);
  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
  TEST_ASSERT_EQUAL_UINT32(2, s_got.len);
  TEST_ASSERT_EQUAL_MEMORY("AB", s_got.last, 2);

  HEAR(0x40, 'A');
  link_frame_rx_skip(&s_rx);
  HEAR(0x81, 'B');
  HEAR(0x40, 'A');
  start(LINK_FRAME_PACKET);
  HEAR(0x81, 'B');
  TEST_ASSERT_EQUAL_UINT32(2, s_got.lost);
  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
}

void test_frame_longer_than_the_buffer_is_told_once_with_its_length(void) {
  uint8_t small[4 + 1];
  small[4] = GUARD;
  link_frame_rx_init(&s_rx, LINK_FRAME_PACKET, small, 4);

  HEAR(0x40, 'A', 'B', 'C');
  HEAR(0x01, 'D', 'E');
  TEST_ASSERT_EQUAL_UINT32(1, s_got.too_long);
  TEST_ASSERT_EQUAL_UINT32(5, s_rx.len);
  TEST_ASSERT_EQUAL_HEX8(GUARD, small[4]);
  HEAR(0x82, 'F');
  TEST_ASSERT_EQUAL_UINT32(1, s_got.too_long);
  TEST_ASSERT_EQUAL_UINT32(0, s_got.frames);

  HEAR(0xC0, 'A', 'B', 'C', 'D');
  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
  TEST_ASSERT_EQUAL_UINT32(4, s_got.len);
}

void test_packet_without_data_makes_no_frame(void) {
  start(LINK_FRAME_PACKET);

  hear(s_frame, 0); /* not even a header */
  HEAR(0xC0);
  TEST_ASSERT_EQUAL_UINT32(0, s_got.frames);
  TEST_ASSERT_EQUAL_UINT32(0, s_got.lost);

  HEAR(0x40, 'A');
  HEAR(0x81); /* the end alone */
  TEST_ASSERT_EQUAL_UINT32(1, s_got.frames);
  TEST_ASSERT_EQUAL_UINT32(1, s_got.len);
}

/* ---- nothing added ---------------------------------------------------------------------------------------------- */

void test_none_sends_the_bytes_as_they_are_in_pieces_of_the_room(void) {
  const uint8_t bytes[] = {0x00, 0xFF, 0xC0, 0x00, 0x0A};
  link_frame_tx_t tx = {.frame = {bytes, sizeof bytes}, .kind = LINK_FRAME_NONE};
  uint8_t p[4] = {0, 0, 0, GUARD};

  TEST_ASSERT_EQUAL_UINT32(0, link_frame_next(&tx, p, 0));
  TEST_ASSERT_EQUAL_UINT32(3, link_frame_next(&tx, p, 3));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(bytes, p, 3);
  TEST_ASSERT_EQUAL_HEX8(GUARD, p[3]);
  TEST_ASSERT_EQUAL_UINT32(2, link_frame_next(&tx, p, 3));
  TEST_ASSERT_EQUAL_HEX8_ARRAY(bytes + 3, p, 2);
  TEST_ASSERT_EQUAL_UINT32(0, link_frame_next(&tx, p, 3));
}
