/**
 * @file fake_uart.c
 * @brief The fake UART controllers (fake_uart.h).
 */
#include "fake_uart.h"

#include <string.h>

#include "freertos/task.h"

#include "host_test.h"
#include "uart_fifo.h"

fake_uart_t g_uart[SOC_UART_NUM];

void fake_uart_clear(uart_port_t port) {
  fake_uart_t* u = &g_uart[port];
  u->line_len = 0;
  u->writes = 0;
  u->fifo = FAKE_UART_FIFO;
  u->stuck = false;
  u->tx_free = 4096;
  u->in_len = 0;
  u->reads = 0;
  u->behind = false;
}

/** @brief The driver has `len` bytes more, and its event says whether the line paused after them. */
static void hears(uart_port_t port, const uint8_t* data, uint32_t len, bool pause) {
  fake_uart_t* u = &g_uart[port];
  if (u->in_len + len > sizeof u->in) {
    host_fail("fake UART: the test sends more than the driver holds");
  }
  memcpy(u->in + u->in_len, data, len);
  u->in_len += len;
  if (u->events != NULL) {
    const uart_event_t e = {.type = UART_DATA, .size = len, .timeout_flag = pause};
    (void)xQueueSend(u->events, &e, 0);
  }
}

void fake_uart_hears(uart_port_t port, const uint8_t* data, uint32_t len) {
  hears(port, data, len, true);
}

void fake_uart_hears_no_pause(uart_port_t port, const uint8_t* data, uint32_t len) {
  hears(port, data, len, false);
}

void fake_uart_overflows(uart_port_t port) {
  const uart_event_t e = {.type = UART_FIFO_OVF};
  (void)xQueueSend(g_uart[port].events, &e, 0);
}

/** @brief Puts bytes on the line. */
static void put(fake_uart_t* u, const void* data, uint32_t len) {
  if (u->line_len + len > sizeof u->line) {
    host_fail("fake UART: more on the line than the test can hold");
  }
  memcpy(u->line + u->line_len, data, len);
  u->line_len += len;
  u->writes++;
}

esp_err_t uart_driver_install(uart_port_t uart_num, int rx_buffer_size, int tx_buffer_size, int queue_size,
                              QueueHandle_t* uart_queue, int intr_alloc_flags) {
  (void)rx_buffer_size, (void)tx_buffer_size, (void)intr_alloc_flags;
  fake_uart_t* u = &g_uart[uart_num];
  if (uart_queue != NULL) {
    u->events = xQueueCreate((UBaseType_t)queue_size, sizeof(uart_event_t));
    if (u->events == NULL) {
      return ESP_FAIL;
    }
    *uart_queue = u->events;
  }
  u->installed = true;
  fake_uart_clear(uart_num);
  return ESP_OK;
}

esp_err_t uart_driver_delete(uart_port_t uart_num) {
  fake_uart_t* u = &g_uart[uart_num];
  if (u->events != NULL) {
    vQueueDelete(u->events);
  }
  u->events = NULL;
  u->installed = false;
  return ESP_OK;
}

bool uart_is_driver_installed(uart_port_t uart_num) {
  return g_uart[uart_num].installed;
}

esp_err_t uart_param_config(uart_port_t uart_num, const uart_config_t* uart_config) {
  g_uart[uart_num].baud = uart_config->baud_rate;
  return ESP_OK;
}

esp_err_t uart_set_pin(uart_port_t uart_num, int tx, int rx, int rts, int cts) {
  (void)uart_num, (void)tx, (void)rx, (void)rts, (void)cts;
  return ESP_OK;
}

esp_err_t uart_set_baudrate(uart_port_t uart_num, uint32_t baudrate) {
  g_uart[uart_num].baud = (int)baudrate;
  return ESP_OK;
}

esp_err_t uart_set_rx_full_threshold(uart_port_t uart_num, int threshold) {
  g_uart[uart_num].rx_full = threshold;
  return ESP_OK;
}

esp_err_t uart_set_rx_timeout(uart_port_t uart_num, uint8_t tout_thresh) {
  (void)uart_num, (void)tout_thresh;
  return ESP_OK;
}

void uart_set_always_rx_timeout(uart_port_t uart_num, bool always_rx_timeout_en) {
  (void)uart_num, (void)always_rx_timeout_en;
}

esp_err_t uart_set_hw_flow_ctrl(uart_port_t uart_num, uart_hw_flowcontrol_t flow_ctrl, uint8_t rx_thresh) {
  (void)uart_num, (void)flow_ctrl, (void)rx_thresh;
  return ESP_OK;
}

esp_err_t uart_disable_rx_intr(uart_port_t uart_num) {
  (void)uart_num;
  return ESP_OK;
}

esp_err_t uart_wait_tx_done(uart_port_t uart_num, uint32_t ticks_to_wait) {
  fake_uart_t* u = &g_uart[uart_num];
  if (u->stuck) {
    vTaskDelay(ticks_to_wait);  // first-ok: the driver blocks its caller, in the simulated time
    return ESP_ERR_TIMEOUT;
  }
  if (u->fifo < FAKE_UART_FIFO) {
    vTaskDelay(1);  // first-ok: the line takes time to go out, in the simulated time
    u->fifo = FAKE_UART_FIFO;
  }
  return ESP_OK;
}

int uart_tx_chars(uart_port_t uart_num, const char* buffer, uint32_t len) {
  fake_uart_t* u = &g_uart[uart_num];
  const uint32_t n = u->stuck ? 0 : len < u->fifo ? len : u->fifo;
  if (n > 0) {
    put(u, buffer, n);
    u->fifo -= n;
  }
  return (int)n;
}

int uart_write_bytes(uart_port_t uart_num, const void* src, size_t size) {
  put(&g_uart[uart_num], src, (uint32_t)size);
  return (int)size;
}

esp_err_t uart_get_tx_buffer_free_size(uart_port_t uart_num, size_t* size) {
  *size = g_uart[uart_num].tx_free;
  return ESP_OK;
}

int uart_read_bytes(uart_port_t uart_num, void* buf, uint32_t length, uint32_t ticks_to_wait) {
  fake_uart_t* u = &g_uart[uart_num];
  u->reads++;
  if (u->in_len == 0 && ticks_to_wait > 0) {
    vTaskDelay(ticks_to_wait);  // first-ok: the driver blocks its caller, in the simulated time
  }
  const uint32_t held = u->behind ? 0 : u->in_len;
  const uint32_t n = length < held ? length : held;
  memcpy(buf, u->in, n);
  u->in_len -= n;
  memmove(u->in, u->in + n, u->in_len);
  return (int)n;
}

bool uart_fifo_repair(uart_port_t uart) {
  fake_uart_t* u = &g_uart[uart];
  const bool was = u->behind;
  if (was) {
    u->behind = false;
    u->in_len = 0;
  }
  return was;
}

esp_err_t uart_flush_input(uart_port_t uart_num) {
  g_uart[uart_num].in_len = 0;
  return ESP_OK;
}
