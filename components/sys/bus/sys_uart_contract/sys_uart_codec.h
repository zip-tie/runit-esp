/**
 * @file sys_uart_codec.h
 * @brief The framing of a FRAMED UART line: COBS and a CRC16.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cmd.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * What a UART line carries, shared by the ports (device_esp_uart) and the console (provider_console):
 *  - a FRAMED line: 00 cobs([frame][crc16 LE]) 00, CRC16-CCITT (poly 0x1021, init 0xFFFF, no reflection, no final
 *    xor);
 *  - a RAW line: the bytes as they are.
 * A frame waits for the line in its owner's link_txq_h (link_txq.h); the writer frames it as it takes it.
 */

/** @brief The CRC16 bytes at the end of a frame. */
#define SYS_UART_CRC_BYTES     2u
/** @brief The most bytes a COBS encoding of `len` bytes takes. */
#define SYS_UART_COBS_MAX(len) ((len) + ((len) / 254u) + 2u)
/** @brief The most bytes of a COBS-encoded frame (CMD_FRAME_MAX and its CRC), between its 0x00s. */
#define SYS_UART_WIRE_MAX      SYS_UART_COBS_MAX(CMD_FRAME_MAX + SYS_UART_CRC_BYTES)
/** @brief The most bytes of a frame on the line, its 0x00s included. */
#define SYS_UART_LINE_MAX      (1u + SYS_UART_WIRE_MAX + 1u)

/**
 * @brief A frame as it goes on a FRAMED line: 00 cobs([frame][crc16]) 00.
 * @param[in]  frame The frame, 1..CMD_FRAME_MAX bytes
 * @param[out] line  Its bytes on the line, room for SYS_UART_LINE_MAX
 * @return Their count.
 */
uint32_t sys_uart_frame(cmd_in_t frame, uint8_t* line);

/**
 * @brief One candidate of a FRAMED line (the bytes between two 0x00), decoded in place, its CRC checked.
 * @param[in,out] buf The candidate's bytes; the decoded frame is written at its start
 * @param[in]     len Their count
 * @return The frame's bytes at `buf`; 0 for anything else (boot text, noise, a frame cut by an overflow).
 */
uint32_t sys_uart_unframe(uint8_t* buf, uint32_t len);

#ifdef __cplusplus
}
#endif
