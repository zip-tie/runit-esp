/**
 * @file uart_fifo.h
 * @brief The repair of a UART's receive FIFO that a reset left behind its line (uart_fifo.md).
 */
#pragma once

#include <stdbool.h>

#include "driver/uart.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Resets the receive FIFO when it is empty and its pointers are apart. For the task that reads the UART, in its loop.
 * @param uart A UART with its driver installed
 * @return true when it was reset: the message being received is cut
 */
bool uart_fifo_repair(uart_port_t uart);

#ifdef __cplusplus
}
#endif
