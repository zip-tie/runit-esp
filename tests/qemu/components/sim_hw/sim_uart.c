/**
 * @file sim_uart.c
 * @brief The UART ports of the board's devices: what a port sends goes to the user, what the user types comes in; with
 * "Loopback" on, what it sends comes back too. Port 0 is the console's and stays QEMU's real one, so its calls go on to
 * ESP-IDF's driver. Port 1 of the chip is the simulation's own line (sim_controls.c), under the same number.
 */
#include <string.h>

#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "sim.h"
#include "sys_device_driver.h"
#include "utils.h"

#define CONSOLE   ((uart_port_t)CONFIG_ESP_CONSOLE_UART_NUM)
#define RING      2048u
#define UART_TYPE 0x004Du

/** @brief Bytes on their way, oldest first. */
typedef struct {
  uint8_t data[RING];
  uint32_t head;  // counts up: the place is the remainder
  uint32_t tail;
} ring_t;

/** @brief A port with a driver. */
typedef struct {
  bool installed;
  QueueHandle_t events;
  uint32_t baud;
  sim_ctl_t* line;
  sim_ctl_t* loopback;
  ring_t rx;
  ring_t tx;
} port_t;

U_PSRAM_BSS static port_t s_port[UART_NUM_MAX];

static uint32_t ring_len(const ring_t* r) {
  return r->head - r->tail;
}

static uint32_t ring_put(ring_t* r, const uint8_t* data, uint32_t len) {
  const uint32_t room = RING - ring_len(r);
  len = len < room ? len : room;
  for (uint32_t i = 0; i < len; i++) {
    r->data[r->head++ % RING] = data[i];
  }
  return len;
}

static uint32_t ring_get(ring_t* r, uint8_t* data, uint32_t len) {
  len = len < ring_len(r) ? len : ring_len(r);
  for (uint32_t i = 0; i < len; i++) {
    data[i] = r->data[r->tail++ % RING];
  }
  return len;
}

/** @brief Bytes come in on a port, then a pause. A full buffer loses them, as a line does. Needs the lock. */
static void receive(port_t* p, const uint8_t* data, uint32_t len) {
  const uint32_t taken = ring_put(&p->rx, data, len);
  const uart_event_t ev = {.type = taken < len ? UART_BUFFER_FULL : UART_DATA, .size = taken, .timeout_flag = true};
  if (p->events != NULL && len > 0) {
    (void)xQueueSend(p->events, &ev, 0);
  }
}

void sim_uart_in(const char* id, const uint8_t* data, size_t len) {
  for (size_t i = 0; i < UART_NUM_MAX; i++) {
    port_t* p = &s_port[i];
    if (p->installed && p->line != NULL && strcmp(p->line->id, id) == 0) {
      receive(p, data, (uint32_t)len);
    }
  }
}

void sim_uart_step(void) {
  static uint8_t part[256];  // the simulation's task only
  for (size_t i = 0; i < UART_NUM_MAX; i++) {
    port_t* p = &s_port[i];
    uint32_t n = 0;
    do {
      sim_lock();
      n = p->installed ? ring_get(&p->tx, part, sizeof(part)) : 0;
      sim_unlock();
      if (n > 0) {
        sim_serial_out(p->line, part, n);
      }
    } while (n > 0);
  }
}

/* ---- The driver's calls ---- */

esp_err_t __real_uart_driver_install(uart_port_t port, int rx, int tx, int queue, QueueHandle_t* events, int flags);
esp_err_t __real_uart_driver_delete(uart_port_t port);
esp_err_t __real_uart_param_config(uart_port_t port, const uart_config_t* cfg);
esp_err_t __real__uart_set_pin6(uart_port_t port, int tx, int rx, int rts, int cts, int dtr, int dsr);
esp_err_t __real_uart_set_rx_timeout(uart_port_t port, const uint8_t symbols);
void __real_uart_set_always_rx_timeout(uart_port_t port, bool on);
esp_err_t __real_uart_set_rx_full_threshold(uart_port_t port, int threshold);
int __real_uart_tx_chars(uart_port_t port, const char* data, uint32_t len);
esp_err_t __real_uart_wait_tx_done(uart_port_t port, uint32_t ticks);
int __real_uart_read_bytes(uart_port_t port, void* buf, uint32_t len, uint32_t ticks);
esp_err_t __real_uart_flush_input(uart_port_t port);
esp_err_t __real_uart_set_baudrate(uart_port_t port, uint32_t baud);
esp_err_t __real_uart_set_hw_flow_ctrl(uart_port_t port, uart_hw_flowcontrol_t mode, uint8_t threshold);
esp_err_t __real_uart_disable_rx_intr(uart_port_t port);
bool __real_uart_is_driver_installed(uart_port_t port);

/** @brief The device a port is of: the UART device being created or running now. */
static uint8_t uart_device(void) {
  const uint8_t id = sys_device_self();
  return sim_device_type(id) == UART_TYPE ? id : SYS_DEVICE_ID_NONE;
}

esp_err_t __wrap_uart_driver_install(uart_port_t port, int rx, int tx, int queue, QueueHandle_t* events, int flags) {
  static const sim_desc_t k_serial = {SIM_SERIAL, "", 1, 0, 0, 0};
  if (port == CONSOLE) {
    return __real_uart_driver_install(port, rx, tx, queue, events, flags);
  }
  port_t* p = &s_port[port];
  QueueHandle_t q = NULL;
  if (events != NULL && queue > 0) {
    q = xQueueCreate((UBaseType_t)queue, sizeof(uart_event_t));
    if (q == NULL) {
      return ESP_ERR_NO_MEM;
    }
    *events = q;
  }
  const uint8_t device = uart_device();
  sim_lock();
  memset(p, 0, sizeof(*p));
  p->events = q;
  p->line = sim_ctl(device, "line", "Serial line", &k_serial, NULL, NULL);
  p->loopback = sim_ctl(device, "loopback", "Loopback", &sim_switch, NULL, NULL);
  p->installed = true;
  sim_unlock();
  return ESP_OK;
}

esp_err_t __wrap_uart_driver_delete(uart_port_t port) {
  if (port == CONSOLE) {
    return __real_uart_driver_delete(port);
  }
  sim_lock();
  QueueHandle_t q = s_port[port].events;
  s_port[port].installed = false;
  s_port[port].events = NULL;
  sim_unlock();
  if (q != NULL) {
    vQueueDelete(q);
  }
  return ESP_OK;
}

bool __wrap_uart_is_driver_installed(uart_port_t port) {
  return port == CONSOLE ? __real_uart_is_driver_installed(port) : port < UART_NUM_MAX && s_port[port].installed;
}

int __wrap_uart_tx_chars(uart_port_t port, const char* data, uint32_t len) {
  if (port == CONSOLE) {
    return __real_uart_tx_chars(port, data, len);
  }
  port_t* p = &s_port[port];
  sim_lock();
  const uint32_t n = ring_put(&p->tx, (const uint8_t*)data, len);
  if (p->loopback->value != 0) {
    receive(p, (const uint8_t*)data, n);
  }
  sim_unlock();
  return (int)n;
}

/** @brief Waits for room as a slow line does: the simulation's task takes the bytes. */
esp_err_t __wrap_uart_wait_tx_done(uart_port_t port, uint32_t ticks) {
  if (port == CONSOLE) {
    return __real_uart_wait_tx_done(port, ticks);
  }
  const TickType_t start = xTaskGetTickCount();
  while (ring_len(&s_port[port].tx) > 0) {
    if (xTaskGetTickCount() - start >= ticks) {
      return ESP_ERR_TIMEOUT;
    }
    vTaskDelay(1);
  }
  return ESP_OK;
}

/** @brief The bytes there now: the device asks only after an event, with no wait. */
int __wrap_uart_read_bytes(uart_port_t port, void* buf, uint32_t len, uint32_t ticks) {
  if (port == CONSOLE) {
    return __real_uart_read_bytes(port, buf, len, ticks);
  }
  sim_lock();
  const uint32_t n = ring_get(&s_port[port].rx, buf, len);
  sim_unlock();
  return (int)n;
}

esp_err_t __wrap_uart_flush_input(uart_port_t port) {
  if (port == CONSOLE) {
    return __real_uart_flush_input(port);
  }
  sim_lock();
  s_port[port].rx.tail = s_port[port].rx.head;
  sim_unlock();
  return ESP_OK;
}

/* The settings of a line have nothing to show: the bytes go through as they are. */

esp_err_t __wrap_uart_param_config(uart_port_t port, const uart_config_t* cfg) {
  return port == CONSOLE ? __real_uart_param_config(port, cfg) : ESP_OK;
}

esp_err_t __wrap__uart_set_pin6(uart_port_t port, int tx, int rx, int rts, int cts, int dtr, int dsr) {
  return port == CONSOLE ? __real__uart_set_pin6(port, tx, rx, rts, cts, dtr, dsr) : ESP_OK;
}

esp_err_t __wrap_uart_set_rx_timeout(uart_port_t port, const uint8_t symbols) {
  return port == CONSOLE ? __real_uart_set_rx_timeout(port, symbols) : ESP_OK;
}

void __wrap_uart_set_always_rx_timeout(uart_port_t port, bool on) {
  if (port == CONSOLE) {
    __real_uart_set_always_rx_timeout(port, on);
  }
}

esp_err_t __wrap_uart_set_rx_full_threshold(uart_port_t port, int threshold) {
  return port == CONSOLE ? __real_uart_set_rx_full_threshold(port, threshold) : ESP_OK;
}

esp_err_t __wrap_uart_set_baudrate(uart_port_t port, uint32_t baud) {
  return port == CONSOLE ? __real_uart_set_baudrate(port, baud) : ESP_OK;
}

esp_err_t __wrap_uart_set_hw_flow_ctrl(uart_port_t port, uart_hw_flowcontrol_t mode, uint8_t threshold) {
  return port == CONSOLE ? __real_uart_set_hw_flow_ctrl(port, mode, threshold) : ESP_OK;
}

esp_err_t __wrap_uart_disable_rx_intr(uart_port_t port) {
  return port == CONSOLE ? __real_uart_disable_rx_intr(port) : ESP_OK;
}
