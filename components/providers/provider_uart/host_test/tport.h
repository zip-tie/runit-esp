/**
 * @file tport.h
 * @brief A UART port with no line (tport.c): it answers INFO with the mode it was made with and keeps its RX hook.
 */
#pragma once

#include "sys_uart_contract.h"

/** @brief The type under which the ports are created. */
#define TPORT_TYPE_ID 0x7F72u

/** @brief The CREATE cfg. */
typedef struct __attribute__((packed)) {
  uint8_t mode; /**< sys_uart_mode_e */
} tport_cfg_t;

/** @brief The reader hooked to the port made last; `cb` NULL: none. */
extern sys_uart_rx_hook_t g_tport_hook;
