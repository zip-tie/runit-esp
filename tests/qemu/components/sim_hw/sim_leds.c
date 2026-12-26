/**
 * @file sim_leds.c
 * @brief The LEDs of an LED strip: the RMT channels of the ESP32-S3 as its driver takes them, and what the LEDs at the end
 * show, as a picture one pixel high.
 *
 * The bytes are taken where the driver hands them over, so the pulses are not seen here (they are in the host tests).
 */
#include <string.h>

#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sim.h"
#include "sys_device_driver.h"
#include "utils.h"

#define LED_STRIP_TYPE 0x0051u
#define STRIPS   2u  // the channel with DMA, and one with the memory of its neighbour
#define LEDS_MAX 1000u
#define RUN_MAX  255u
#define RGB_LEDS  1u  // led_strip_type_e
#define RGBW_LEDS 2u

/** @brief The driver's create struct (device_esp_led_strip.c). */
typedef struct __attribute__((packed)) {
  sys_io_pin_t pin;
  uint16_t count;
  uint8_t type;
  uint8_t max_pct;
} strip_cfg_t;

/** @brief A channel with the strip on its pin. */
typedef struct {
  volatile bool used;
  volatile bool sending;
  volatile bool drawn;  // the picture is due on the line
  strip_cfg_t cfg;
  sim_ctl_t* picture;
  rmt_tx_done_callback_t done;
  void* ctx;
  uint16_t led[LEDS_MAX];  // RGB565
} strip_t;

U_PSRAM_BSS static strip_t s_strip[STRIPS];
static uint8_t s_encoder;  // its address is the encoder every strip gets: it is never run

static strip_t* strip_of(rmt_channel_handle_t channel) {
  return (strip_t*)channel;
}

/** @brief Finds the config of the strip whose data line is this GPIO; the device's ID, or SYS_DEVICE_ID_NONE. */
static uint8_t strip_find(int gpio, strip_cfg_t* cfg) {
  for (uint8_t id = 0; id < SYS_DEVICE_COUNT; id++) {
    if (sim_device_type(id) == LED_STRIP_TYPE) {
      memcpy(cfg, sim_device_cfg(id), sizeof(*cfg));
      if (cfg->pin.pin == gpio) {
        return id;
      }
    }
  }
  return SYS_DEVICE_ID_NONE;
}

/* ---- ESP-IDF's calls ---- */

esp_err_t __wrap_rmt_new_tx_channel(const rmt_tx_channel_config_t* config, rmt_channel_handle_t* ret_chan) {
  static const sim_desc_t k_picture = {SIM_DISPLAY, "%", 10, 0, 1000, 1000};
  strip_cfg_t cfg;
  const uint8_t id = strip_find(config->gpio_num, &cfg);
  for (size_t i = 0; id != SYS_DEVICE_ID_NONE && i < STRIPS; i++) {
    strip_t* s = &s_strip[i];
    if (!s->used) {
      memset(s, 0, sizeof(*s));
      s->cfg = cfg;
      s->picture = sim_ctl(id, "picture", "LEDs", &k_picture, NULL, s);
      s->used = true;
      *ret_chan = (rmt_channel_handle_t)s;
      return ESP_OK;
    }
  }
  return ESP_ERR_NOT_FOUND;
}

esp_err_t __wrap_rmt_del_channel(rmt_channel_handle_t channel) {
  sim_lock();
  strip_of(channel)->used = false;
  sim_ctl_hide(strip_of(channel)->picture);
  sim_unlock();
  return ESP_OK;
}

esp_err_t __wrap_rmt_enable(rmt_channel_handle_t channel) {
  return ESP_OK;
}

esp_err_t __wrap_rmt_disable(rmt_channel_handle_t channel) {
  return ESP_OK;
}

esp_err_t __wrap_rmt_new_simple_encoder(const rmt_simple_encoder_config_t* config, rmt_encoder_handle_t* ret_encoder) {
  *ret_encoder = (rmt_encoder_handle_t)&s_encoder;
  return ESP_OK;
}

esp_err_t __wrap_rmt_del_encoder(rmt_encoder_handle_t encoder) {
  return ESP_OK;
}

esp_err_t __wrap_rmt_tx_register_event_callbacks(rmt_channel_handle_t channel, const rmt_tx_event_callbacks_t* cbs, void* ctx) {
  strip_of(channel)->done = cbs->on_trans_done;
  strip_of(channel)->ctx = ctx;
  return ESP_OK;
}

/** @brief The picture is out. In an interrupt. */
static void sent(void* arg) {
  strip_t* s = arg;
  static const rmt_tx_done_event_data_t k_event = {0};
  s->sending = false;
  (void)s->done((rmt_channel_handle_t)s, &k_event, s->ctx);
}

esp_err_t __wrap_rmt_transmit(rmt_channel_handle_t channel, rmt_encoder_handle_t encoder, const void* payload,
                              size_t bytes, const rmt_transmit_config_t* config) {
  strip_t* s = strip_of(channel);
  const uint8_t* at = payload;
  const size_t step = s->cfg.type == RGBW_LEDS ? 4u : 3u;
  const size_t red = s->cfg.type == RGB_LEDS ? 0u : 1u;
  sim_lock();
  for (size_t i = 0; i < LEDS_MAX && (i + 1u) * step <= bytes; i++, at += step) {
    const uint32_t white = step == 4u ? at[3] : 0u;
    const uint32_t r = at[red] + white, g = at[1u - red] + white, b = at[2] + white;
    s->led[i] = (uint16_t)(((r < 255u ? r : 255u) >> 3) << 11 | ((g < 255u ? g : 255u) >> 2) << 5 | (b < 255u ? b : 255u) >> 3);
  }
  s->drawn = true;
  sim_unlock();
  s->sending = true;
  sim_interrupt(sent, s);
  return ESP_OK;
}

esp_err_t __wrap_rmt_tx_wait_all_done(rmt_channel_handle_t channel, int timeout_ms) {
  for (int ms = 0; strip_of(channel)->sending; ms += (int)portTICK_PERIOD_MS) {
    if (ms > timeout_ms) {
      return ESP_ERR_TIMEOUT;
    }
    vTaskDelay(1);
  }
  return ESP_OK;
}

/* ---- The line ---- */

bool sim_leds_told(const sim_ctl_t* ctl, uint16_t* width, uint16_t* height) {
  if (sim_device_type(ctl->device) != LED_STRIP_TYPE) {
    return false;
  }
  strip_t* s = ctl->ctx;
  *width = s->cfg.count;
  *height = 1;
  s->drawn = true;
  return true;
}

void sim_leds_step(void) {
  static uint8_t runs[LEDS_MAX * 3u];  // the simulation's task only
  for (size_t i = 0; i < STRIPS; i++) {
    strip_t* s = &s_strip[i];
    if (!s->used || !s->drawn || s->picture->tell) {
      continue;
    }
    size_t n = 0;
    sim_lock();
    s->drawn = false;
    for (size_t x = 0; x < s->cfg.count;) {
      size_t count = 1;
      while (count < RUN_MAX && x + count < s->cfg.count && s->led[x + count] == s->led[x]) {
        count++;
      }
      runs[n++] = (uint8_t)count;
      runs[n++] = (uint8_t)(s->led[x] >> 8);
      runs[n++] = (uint8_t)s->led[x];
      x += count;
    }
    sim_unlock();
    sim_row_out(s->picture, 0, runs, n);
    sim_picture_out(s->picture);
  }
}
