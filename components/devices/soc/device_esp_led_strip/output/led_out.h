/**
 * @file led_out.h
 * @brief The data line of an LED strip: sends the bytes of a picture with the timing the LEDs need, while the caller goes on.
 * One picture at a time: the frame is the caller's while nothing is being sent.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "errors.h"

/** @brief An open data line with its frame. */
typedef struct led_out_s led_out_t;

/**
 * @brief Opens the data line on a pin of the chip: takes a free transmit channel.
 * @param[in]  id    The device, for the error
 * @param[in]  gpio  The GPIO
 * @param[in]  bytes Bytes of a frame
 * @param[out] out   The line; NULL on an error
 * @return NULL, ERR_NO_MEM, ERR_IO_PULSE_CHANNELS_EXHAUSTED when every channel is in use, or ESP-IDF's error
 */
MUST_USE err_h led_out_open(uint8_t id, uint8_t gpio, uint32_t bytes, led_out_t** out);

/** @brief The next picture's bytes, first LED first. Written only while the line is not busy. */
uint8_t* led_out_frame(led_out_t* o);

/** @brief Whether a picture is on its way. */
bool led_out_busy(const led_out_t* o);

/** @brief Starts sending the frame. The line is not busy. */
MUST_USE err_h led_out_send(led_out_t* o);

/** @brief Waits until the picture on its way is out. */
MUST_USE err_h led_out_wait(led_out_t* o);

/** @brief Ends what is being sent and gives the channel and the memory back. NULL is fine. */
MUST_USE err_h led_out_close(led_out_t* o);
