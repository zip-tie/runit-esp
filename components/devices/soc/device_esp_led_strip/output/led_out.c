/**
 * @file led_out.c
 * @brief The data line of an LED strip on ESP-IDF's RMT driver (led_out.h).
 *
 * A bit is a pulse of 1.2 us, short for 0 and long for 1, with times that every kind of LED here takes; a pause ends the
 * picture. The driver finds a free channel by itself. On a chip whose RMT has DMA the first line gets the one channel that
 * can use it.
 *
 * The interrupt that makes the pulses runs while the flash is written (RMT_TX_ISR_CACHE_SAFE), so all it reads is in internal
 * RAM: a line whose memory is not refilled in time sends wrong colours, and they stay until the next picture.
 */
#include "led_out.h"

#include <stdatomic.h>

#include "board_mem.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "errors_esp.h"
#include "esp_attr.h"
#include "kconfig/device_esp_led_strip.h"
#include "soc/soc_caps.h"
#include "sys_io_errors.h"

#define TICKS_PER_US 10u
#define BITS         8u
#define PAUSE_US     300u  // the longest of the LEDs' (the newer WS2812: 280 us)
#define BIT_NS       1200u

/** @brief Longest time a whole picture takes, with room for the interrupts that wait. */
#define SEND_MS_MAX (CONFIG_ESP_LED_STRIP_LEDS_MAX * 4u * BITS * BIT_NS / 1000000u + 50u)

struct led_out_s {
  rmt_channel_handle_t channel;
  rmt_encoder_handle_t encoder;
  atomic_bool busy;  // cleared by the interrupt at the end of a picture
  bool dma;          // this line has the channel with DMA
  uint32_t bytes;
  uint8_t frame[];
};

/** @brief The channel with DMA is taken. */
static atomic_bool s_dma_used;

/** @brief A pulse: high, then low, in ticks. */
#define PULSE(high, low) ((rmt_symbol_word_t){.duration0 = (high), .level0 = 1, .duration1 = (low), .level1 = 0})

/**
 * @brief Makes the pulses of the next byte, or of the pause after the last one. In the interrupt (rmt_encode_simple_cb_t).
 * @return The pulses written; 0 when a byte does not fit.
 */
static size_t IRAM_ATTR encode(const void* data, size_t size, size_t written, size_t room, rmt_symbol_word_t* out,
                               bool* done, void* arg) {
  (void)arg;
  if (room < BITS) {
    return 0;
  }
  const size_t at = written / BITS;
  if (at >= size) {
    out[0] = (rmt_symbol_word_t){.duration0 = PAUSE_US * TICKS_PER_US / 2u, .duration1 = PAUSE_US * TICKS_PER_US / 2u};
    *done = true;
    return 1;
  }
  const uint8_t byte = ((const uint8_t*)data)[at];
  for (uint32_t i = 0; i < BITS; i++) {
    out[i] = byte & (0x80u >> i) ? PULSE(7, 5) : PULSE(3, 9);
  }
  return BITS;
}

/** @brief A picture is out. In the interrupt. */
static bool IRAM_ATTR sent(rmt_channel_handle_t channel, const rmt_tx_done_event_data_t* event, void* ctx) {
  (void)channel, (void)event;
  atomic_store_explicit(&((led_out_t*)ctx)->busy, false, memory_order_release);
  return false;
}

/** @brief Takes a channel: the one with DMA when no line has it, else one with more memory. */
static esp_err_t take_channel(led_out_t* o, uint8_t gpio) {
  rmt_tx_channel_config_t cfg = {
      .gpio_num = (gpio_num_t)gpio,
      .clk_src = RMT_CLK_SRC_DEFAULT,
      .resolution_hz = TICKS_PER_US * 1000000u,
      .mem_block_symbols = CONFIG_ESP_LED_STRIP_MEM_BLOCKS * SOC_RMT_MEM_WORDS_PER_CHANNEL,
      .trans_queue_depth = 2,
  };
#if SOC_RMT_SUPPORT_DMA
  o->dma = !atomic_exchange(&s_dma_used, true);
  if (o->dma) {
    cfg.mem_block_symbols = CONFIG_ESP_LED_STRIP_DMA_SYMBOLS;
    cfg.flags.with_dma = 1;
  }
#endif
  return rmt_new_tx_channel(&cfg, &o->channel);
}

err_h led_out_open(uint8_t id, uint8_t gpio, uint32_t bytes, led_out_t** out) {
  *out = NULL;
  led_out_t* o = board_mem_calloc((uint32_t)sizeof(*o) + bytes, BOARD_MEM_INTERNAL);
  ERR_CHECK(o != NULL, ERR_NO_MEM, .size = (uint32_t)sizeof(*o) + bytes);
  *out = o;  // from here on led_out_close() undoes what was done
  o->bytes = bytes;
  const esp_err_t rc = take_channel(o, gpio);
  ERR_CHECK(rc != ESP_ERR_NOT_FOUND, ERR_IO_PULSE_CHANNELS_EXHAUSTED, .id = id, .pin = gpio);
  ERR_TRY_ESP(rc);
  const rmt_simple_encoder_config_t encoder = {.callback = encode, .min_chunk_size = BITS};
  ERR_TRY_ESP(rmt_new_simple_encoder(&encoder, &o->encoder));
  const rmt_tx_event_callbacks_t events = {.on_trans_done = sent};
  ERR_TRY_ESP(rmt_tx_register_event_callbacks(o->channel, &events, o));
  return ERR_ESP(rmt_enable(o->channel));
}

uint8_t* led_out_frame(led_out_t* o) {
  return o->frame;
}

bool led_out_busy(const led_out_t* o) {
  return atomic_load_explicit(&o->busy, memory_order_acquire);
}

err_h led_out_send(led_out_t* o) {
  static const rmt_transmit_config_t k_once = {.flags.queue_nonblocking = 1};
  atomic_store_explicit(&o->busy, true, memory_order_release);
  const esp_err_t rc = rmt_transmit(o->channel, o->encoder, o->frame, o->bytes, &k_once);
  if (rc != ESP_OK) {
    atomic_store_explicit(&o->busy, false, memory_order_release);
  }
  return ERR_ESP(rc);
}

err_h led_out_wait(led_out_t* o) {
  return ERR_ESP(rmt_tx_wait_all_done(o->channel, (int)SEND_MS_MAX));
}

err_h led_out_close(led_out_t* o) {
  if (o == NULL) {
    return NULL;
  }
  esp_err_t rc = ESP_OK;
  if (o->channel != NULL) {
    (void)rmt_disable(o->channel);  // refused when open() failed before it was enabled
    rc = rmt_del_channel(o->channel);
  }
  if (o->encoder != NULL) {
    (void)rmt_del_encoder(o->encoder);
  }
  if (o->dma) {
    atomic_store(&s_dma_used, false);
  }
  board_mem_free(o);
  return ERR_ESP(rc);
}
