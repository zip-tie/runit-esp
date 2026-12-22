/**
 * @file link_frame.h
 * @brief The framing of a link (link_frame.md): a frame out as the pieces the link takes, and what comes in joined into
 * whole frames. One interface for every link; what the link itself keeps apart is its kind (link_frame_e).
 *
 * @usage Out: for each frame, until link_frame_next() returns 0:
 *   link_frame_tx_t tx = {.frame = {data, len}, .kind = LINK_FRAME_PACKET};
 *   while ((n = link_frame_next(&tx, packet, room)) > 0) { ... send n bytes of packet ... }
 * @usage In: for each packet or run of bytes, until link_frame_rx() returns LINK_FRAME_MORE:
 *   cmd_in_t in = {data, len};
 *   while ((got = link_frame_rx(&rx, &in)) != LINK_FRAME_MORE) { ... LINK_FRAME_READY: rx.len bytes at rx.buf ... }
 *
 * Only bytes are handled here: no link, no task, no lock, no memory of its own. The buffers, the errors to report and
 * the size of a packet are the link's.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cmd.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What a link keeps apart by itself, and so what the framing adds. */
typedef enum {
  LINK_FRAME_NONE = 0,  /**< Whole frames, or none are needed: the bytes as they are. Only a way out has this kind */
  LINK_FRAME_PACKET,    /**< Packets, whole and in order: a header byte in front of each (LINK_PACKET_*) */
  LINK_FRAME_STREAM,    /**< Bytes, with noise and other text among them: 00 cobs([frame][crc16 LE]) 00 */
} link_frame_e;

/* The header byte of a LINK_FRAME_PACKET packet. A frame in one packet has 0xC0. */
//#ref-defines link_packet @alias Packet header @prefix LINK_PACKET_
#define LINK_PACKET_LAST       0x80u  //@alias Last packet @description Bit 7: the last packet of a frame
#define LINK_PACKET_FIRST      0x40u  //@alias First packet @description Bit 6: the first packet of a frame; the counter restarts at 0
#define LINK_PACKET_COUNT_MASK 0x3Fu  //@alias Packet counter mask @description Bits 0-5: the packet counter, modulo 64

/** @brief The CRC16 bytes after a frame on a LINK_FRAME_STREAM link. */
#define LINK_FRAME_CRC_BYTES       2u
/** @brief The most bytes a frame of `len` bytes takes between its two 0x00: the frame and its CRC, COBS-encoded. */
#define LINK_FRAME_CODE_BYTES(len) ((len) + LINK_FRAME_CRC_BYTES + ((len) + LINK_FRAME_CRC_BYTES) / 254u + 2u)
/** @brief The most bytes a frame of `len` bytes takes on a LINK_FRAME_STREAM link, its two 0x00 included. */
#define LINK_FRAME_LINE_BYTES(len) (1u + LINK_FRAME_CODE_BYTES(len) + 1u)

/** @brief A LINK_FRAME_STREAM receiver's buffer: the longest frame as it comes in. A LINK_FRAME_PACKET one: CMD_FRAME_MAX. */
#define LINK_FRAME_CODE_MAX LINK_FRAME_CODE_BYTES(CMD_FRAME_MAX)
/** @brief The room for the longest frame on a LINK_FRAME_STREAM link. */
#define LINK_FRAME_LINE_MAX LINK_FRAME_LINE_BYTES(CMD_FRAME_MAX)

/** @brief A frame on its way out: set `frame` and `kind`, the rest 0. */
typedef struct {
  cmd_in_t frame; /**< The frame, 1..CMD_FRAME_MAX bytes; it stays where it is until the last piece is made */
  uint32_t done;  /**< Its bytes in the pieces made so far */
  uint8_t kind;   /**< link_frame_e */
  uint8_t count;  /**< The pieces made so far, modulo 256 */
} link_frame_tx_t;

/**
 * @brief The next piece of a frame: a packet, or on a LINK_FRAME_STREAM link the whole frame at once.
 * @param[in,out] tx   The frame
 * @param[out]    out  The piece, not the frame's own bytes
 * @param[in]     room Its room: the longest packet, header included, or LINK_FRAME_LINE_BYTES(the frame's length)
 * @return The piece's bytes; 0 when the frame is all out, or when `room` has none for it.
 */
uint32_t link_frame_next(link_frame_tx_t* tx, uint8_t* out, uint32_t room);

/** @brief What link_frame_rx() came to. */
typedef enum {
  LINK_FRAME_MORE = 0,  /**< The bytes given are used up and no frame is whole yet */
  LINK_FRAME_READY,     /**< A frame: `len` bytes at `buf`, until the next call */
  LINK_FRAME_LOST,      /**< LINK_FRAME_PACKET: not the packet `expected`; what comes up to the next first one is dropped */
  LINK_FRAME_TOO_LONG,  /**< LINK_FRAME_PACKET: a frame longer than `cap`, `len` bytes so far; dropped likewise */
} link_frame_got_e;

/** @brief A way in: the frame being joined (link_frame_rx_init). */
typedef struct {
  uint8_t* buf;      /**< The owner's buffer */
  uint32_t cap;      /**< Its bytes */
  uint32_t len;      /**< A frame's bytes (LINK_FRAME_READY, LINK_FRAME_TOO_LONG) */
  uint32_t fill;     /**< The bytes joined so far */
  uint8_t kind;      /**< link_frame_e */
  uint8_t expected;  /**< LINK_FRAME_PACKET: the counter of the next packet */
  bool skip;         /**< What comes is dropped up to where a frame can start */
} link_frame_rx_t;

/**
 * @brief Starts a way in, or starts it over: what was joined so far is dropped.
 * @param[out] rx   The way in
 * @param[in]  kind LINK_FRAME_PACKET or LINK_FRAME_STREAM
 * @param[in]  buf  Its buffer, the owner's: CMD_FRAME_MAX bytes for packets, LINK_FRAME_CODE_MAX for a stream
 * @param[in]  cap  The buffer's bytes
 */
void link_frame_rx_init(link_frame_rx_t* rx, link_frame_e kind, uint8_t* buf, uint32_t cap);

/**
 * @brief Bytes of the link were lost: drops what was joined so far, and what comes up to where a frame can start.
 * @param[in,out] rx The way in
 */
void link_frame_rx_skip(link_frame_rx_t* rx);

/**
 * @brief Joins what came in, up to the end of the next frame. Call it again until it returns LINK_FRAME_MORE.
 *
 * On a stream the bytes that are no frame (text, noise, a frame cut short or hit by an error) are dropped without a word.
 * @param[in,out] rx The way in
 * @param[in,out] in What came: one packet, or any run of a stream's bytes. The bytes used are taken off its start
 * @return What it came to.
 */
link_frame_got_e link_frame_rx(link_frame_rx_t* rx, cmd_in_t* in);

#ifdef __cplusplus
}
#endif
