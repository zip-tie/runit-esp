/**
 * @file uart_fifo_esp.c
 * @brief The repair of the receive FIFO (uart_fifo.h) on the UART's registers.
 */
#include "uart_fifo.h"

#include "hal/uart_ll.h"
#include "sdkconfig.h"
#include "utils.h"

/** @brief Keeps this core's interrupts off the few registers read and written together */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/**
 * @brief Whether the FIFO is empty by its count and not by its pointers.
 * @param hw The UART's registers
 * @return true when it is behind its line
 */
static bool is_behind(uart_dev_t* hw) {
  const typeof(hw->mem_rx_status) at = {.val = hw->mem_rx_status.val};
#if CONFIG_IDF_TARGET_ESP32
  const bool apart = at.rd_addr != at.wr_addr;
#else
  const bool apart = at.apb_rx_raddr != at.rx_waddr;
#endif
  return apart && uart_ll_get_rxfifo_len(hw) == 0;
}

bool uart_fifo_repair(uart_port_t uart) {
  uart_dev_t* hw = UART_LL_GET_HW(uart);
  if (!is_behind(hw)) {
    return false;
  }
  U_CRITICAL_GUARD(&s_lock);
  // Again: a byte that came between the two registers' reads looks the same once, and is counted by now.
  if (!is_behind(hw)) {
    return false;
  }
  uart_ll_rxfifo_rst(hw);
  return true;
}
