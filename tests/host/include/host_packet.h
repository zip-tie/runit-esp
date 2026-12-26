/**
 * @file host_packet.h
 * @brief A data-matrix packet for the inputs of the tests' ports: its two parts as one run of bytes.
 */
#pragma once

#include <string.h>

#include "cmd.h"

/** @brief The most bytes host_packet_join keeps: a frame and a little more, so that a test sees one that is too long. */
#define HOST_PACKET_MAX (CMD_FRAME_MAX + 8u)

/**
 * @brief Joins a packet's parts.
 * @param[out] out  The bytes, as many as fit.
 * @param[in]  head The packet, or its first part.
 * @param[in]  body The rest of a packet in two parts.
 * @return The packet's length, also when it is over HOST_PACKET_MAX.
 */
static inline uint32_t host_packet_join(uint8_t out[HOST_PACKET_MAX], cmd_in_t head, cmd_in_t body) {
  const uint32_t first = head.len < HOST_PACKET_MAX ? head.len : HOST_PACKET_MAX;
  const uint32_t rest = body.len < HOST_PACKET_MAX - first ? body.len : HOST_PACKET_MAX - first;
  if (first > 0) {
    memcpy(out, head.data, first);
  }
  if (rest > 0) {
    memcpy(out + first, body.data, rest);
  }
  return head.len + body.len;
}
