/**
 * @file esp_gpio_frame.h
 * @brief The edges of a frame that the hardware timed. Apart from the chip's headers, so its tests run on a computer.
 */
#pragma once

#include "sys_io_contract.h"

/**
 * @brief The edges of a frame an RMT receiver took (esp_gpio_frame.c), into `edges`: `us` and `count`.
 * @param[in]     words The receiver's symbols (rmt_symbol_word_t): two levels each, 15 bits of us and the level in the 16th
 * @param[in]     n     How many
 * @param[in]     end   When the frame was over: the low half of board_time_uptime_us()
 * @param[in,out] edges `us`, `max`, `mode` and `frame_us` set
 */
void esp_gpio_frame_edges(const uint32_t* words, size_t n, uint32_t end, sys_io_edges_t* edges);
