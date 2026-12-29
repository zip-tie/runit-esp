/**
 * @file fake_uart.h
 * @brief A UART controller for host tests: the bytes that went on its line, what it hears, a line that stands still.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/uart.h"

/** @brief Room on a line: more than the longest TX queue that an option allows. */
#define FAKE_UART_LINE 40960u

typedef struct {
  bool installed;
  QueueHandle_t events;
  uint8_t line[FAKE_UART_LINE];  /**< What went on the line, in order */
  uint32_t line_len;
  uint32_t writes;     /**< Calls that put bytes on the line */
  uint32_t fifo;       /**< Free bytes of the TX FIFO: refilled by uart_wait_tx_done */
  bool stuck;          /**< CTS holds the line: the FIFO never empties */
  uint32_t tx_free;    /**< Free bytes of the driver's TX buffer (uart_write_bytes) */
  uint8_t in[2048];    /**< What it heard and nobody read */
  uint32_t in_len;
  uint32_t reads;      /**< Calls that read what it heard */
  bool behind;         /**< The FIFO keeps back what it hears, until uart_fifo_repair drops that and puts it right */
  int baud;
  int rx_full;         /**< Bytes in the receive FIFO that raise the interrupt; 0: the driver's own */
} fake_uart_t;

/** @brief The TX FIFO of the chip. */
#define FAKE_UART_FIFO 128u

extern fake_uart_t g_uart[SOC_UART_NUM];

/** @brief Forgets what went on the line, and lets it go. The installed driver stays. */
void fake_uart_clear(uart_port_t port);
/** @brief The line brings `len` bytes, then a pause: they wait in the driver, and it says so. */
void fake_uart_hears(uart_port_t port, const uint8_t* data, uint32_t len);
/** @brief The line brings `len` bytes and no pause, or one whose event found the driver's queue full. */
void fake_uart_hears_no_pause(uart_port_t port, const uint8_t* data, uint32_t len);
/** @brief The line brought more than the FIFO holds: the driver says that bytes were lost. */
void fake_uart_overflows(uart_port_t port);
