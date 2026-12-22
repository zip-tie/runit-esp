/**
 * @file uart_vfs.h
 * @brief The one call of ESP-IDF's UART VFS that provider_console makes, for host tests.
 */
#pragma once

static inline void uart_vfs_dev_use_driver(int uart_num) {
  (void)uart_num;
}
