/**
 * @file sim_spi.c
 * @brief ESP-IDF's spi_master calls: every transfer is taken at once, its callbacks run where the driver runs them (in the
 * caller for a polled one, in an interrupt for a queued one). A display's bytes go to its panel (sim_lcd.c); another chip
 * takes everything and is read as zeros.
 */
#include <stdlib.h>
#include <string.h>

#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "sim.h"

#define LCD_RDDPM 0x0Au  // the display controllers' "read power mode"

/** @brief A queued transfer on its way to the interrupt. */
typedef struct {
  spi_device_handle_t dev;
  spi_transaction_t* t;
} job_t;

struct spi_device_t {
  spi_device_interface_config_t cfg;
  sim_lcd_t* lcd;      // NULL: another chip
  QueueHandle_t done;  // the finished ones, for get_trans_result
  uint32_t next;       // in job[]
  job_t job[];         // cfg.queue_size
};

esp_err_t __wrap_spi_bus_initialize(spi_host_device_t host, const spi_bus_config_t* cfg, spi_dma_chan_t dma) {
  (void)host, (void)cfg, (void)dma;
  return ESP_OK;
}

esp_err_t __wrap_spi_bus_free(spi_host_device_t host) {
  (void)host;
  return ESP_OK;
}

esp_err_t __wrap_spi_bus_add_device(spi_host_device_t host, const spi_device_interface_config_t* cfg,
                                    spi_device_handle_t* out) {
  (void)host;
  spi_device_handle_t dev = calloc(1, sizeof(*dev) + (size_t)cfg->queue_size * sizeof(job_t));
  if (dev == NULL) {
    return ESP_ERR_NO_MEM;
  }
  dev->cfg = *cfg;
  dev->done = xQueueCreate((UBaseType_t)cfg->queue_size, sizeof(spi_transaction_t*));
  if (dev->done == NULL) {
    free(dev);
    return ESP_ERR_NO_MEM;
  }
  dev->lcd = sim_lcd_attach(cfg->spics_io_num);
  *out = dev;
  return ESP_OK;
}

esp_err_t __wrap_spi_bus_remove_device(spi_device_handle_t dev) {
  if (dev->lcd != NULL) {
    sim_lcd_detach(dev->lcd);
  }
  vQueueDelete(dev->done);
  free(dev);
  return ESP_OK;
}

static const uint8_t* sent_bytes(const spi_transaction_t* t) {
  return t->flags & SPI_TRANS_USE_TXDATA ? t->tx_data : t->tx_buffer;
}

/** @brief What the chip answers during a transfer. */
static void answer(spi_device_handle_t dev, spi_transaction_t* t) {
  const size_t n = (t->rxlength != 0 ? t->rxlength : t->length) / 8u;
  uint8_t* rx = t->flags & SPI_TRANS_USE_RXDATA ? t->rx_data : t->rx_buffer;
  const uint8_t* tx = sent_bytes(t);
  if (rx != NULL) {
    memset(rx, 0, n);
    if (dev->lcd != NULL && n == 2 && tx != NULL && tx[0] == LCD_RDDPM) {
      rx[1] = sim_lcd_power_mode(dev->lcd);
    }
  }
}

/** @brief The transfer between its callbacks: the first one sets the pins it goes with. */
static void run_transfer(spi_device_handle_t dev, spi_transaction_t* t) {
  if (dev->cfg.pre_cb != NULL) {
    dev->cfg.pre_cb(t);
  }
  const uint8_t* tx = sent_bytes(t);
  if (dev->lcd != NULL && tx != NULL && t->length >= 8u) {
    sim_lcd_take(dev->lcd, tx, t->length / 8u);
  }
  if (dev->cfg.post_cb != NULL) {
    dev->cfg.post_cb(t);
  }
}

esp_err_t __wrap_spi_device_polling_transmit(spi_device_handle_t dev, spi_transaction_t* t) {
  answer(dev, t);
  run_transfer(dev, t);
  return ESP_OK;
}

/** @brief The interrupt at the end of a queued transfer. */
static void job_done(void* arg) {
  const job_t* job = arg;
  BaseType_t woken = pdFALSE;
  spi_device_handle_t dev = job->dev;
  spi_transaction_t* t = job->t;
  run_transfer(dev, t);
  (void)xQueueSendFromISR(dev->done, &t, &woken);
  portYIELD_FROM_ISR(woken);
}

esp_err_t __wrap_spi_device_queue_trans(spi_device_handle_t dev, spi_transaction_t* t, uint32_t ticks) {
  (void)ticks;
  answer(dev, t);
  job_t* job = &dev->job[dev->next++ % (uint32_t)dev->cfg.queue_size];  // the driver keeps no more than these in flight
  *job = (job_t){.dev = dev, .t = t};
  sim_interrupt(job_done, job);
  return ESP_OK;
}

esp_err_t __wrap_spi_device_get_trans_result(spi_device_handle_t dev, spi_transaction_t** t, uint32_t ticks) {
  return xQueueReceive(dev->done, t, ticks) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}
