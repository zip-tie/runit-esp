/**
 * @file fake_rmt.c
 * @brief The fake RMT (fake_rmt.h): it runs the firmware's encoder as the driver does, a part of the memory at a time, and
 *        reads the pulses back as an LED does.
 */
#include "fake_rmt.h"

#include <string.h>

#include "host_test.h"
#include "soc/soc_caps.h"

#define CHANNELS 4u
#define PAUSE_TICKS_MIN 2800u  // 280 us at 10 MHz

struct rmt_channel_t {
  bool used;     // or its memory is another channel's
  bool enabled;
  uint8_t gpio;
  uint8_t blocks;
  uint32_t room;  // symbols of a refill
  rmt_tx_done_callback_t done;
  void* ctx;
};

struct rmt_encoder_t {
  rmt_simple_encoder_config_t cfg;
  bool used;
};

fake_leds_t g_leds[8];
bool g_rmt_quick;

static struct rmt_channel_t s_channel[CHANNELS];
static struct rmt_encoder_t s_encoder[CHANNELS];

void fake_rmt_reset(void) {
  for (uint32_t i = 0; i < CHANNELS; i++) {
    TEST_ASSERT_FALSE_MESSAGE(s_channel[i].used, "a channel was not given back");
    TEST_ASSERT_FALSE_MESSAGE(s_encoder[i].used, "an encoder was not given back");
  }
  memset(g_leds, 0, sizeof g_leds);
  g_rmt_quick = true;
}

esp_err_t rmt_new_tx_channel(const rmt_tx_channel_config_t* cfg, rmt_channel_handle_t* ret_chan) {
  TEST_ASSERT_EQUAL_UINT32(10000000, cfg->resolution_hz);
  const bool dma = cfg->flags.with_dma != 0;
  const uint32_t blocks =
      dma ? 1u : (uint32_t)(cfg->mem_block_symbols + SOC_RMT_MEM_WORDS_PER_CHANNEL - 1) / SOC_RMT_MEM_WORDS_PER_CHANNEL;
  for (uint32_t i = dma ? CHANNELS - 1u : 0u; i + blocks <= CHANNELS; i++) {
    bool is_free = true;
    for (uint32_t b = 0; b < blocks; b++) {
      is_free = is_free && !s_channel[i + b].used;
    }
    if (!is_free) {
      continue;
    }
    for (uint32_t b = 0; b < blocks; b++) {
      s_channel[i + b].used = true;
    }
    s_channel[i].gpio = (uint8_t)cfg->gpio_num;
    s_channel[i].blocks = (uint8_t)blocks;
    s_channel[i].room = (uint32_t)cfg->mem_block_symbols / 2u;
    g_leds[cfg->gpio_num].open = true;
    g_leds[cfg->gpio_num].dma = dma;
    *ret_chan = &s_channel[i];
    return ESP_OK;
  }
  return ESP_ERR_NOT_FOUND;
}

esp_err_t rmt_del_channel(rmt_channel_handle_t ch) {
  TEST_ASSERT_FALSE_MESSAGE(ch->enabled, "an enabled channel is not deleted");
  g_leds[ch->gpio].open = false;
  const uint32_t blocks = ch->blocks;
  for (uint32_t b = 0; b < blocks; b++) {
    ch[b] = (struct rmt_channel_t){0};
  }
  return ESP_OK;
}

esp_err_t rmt_enable(rmt_channel_handle_t ch) {
  ch->enabled = true;
  return ESP_OK;
}

esp_err_t rmt_disable(rmt_channel_handle_t ch) {
  ch->enabled = false;
  return ESP_OK;
}

esp_err_t rmt_new_simple_encoder(const rmt_simple_encoder_config_t* cfg, rmt_encoder_handle_t* ret) {
  for (uint32_t i = 0; i < CHANNELS; i++) {
    if (!s_encoder[i].used) {
      s_encoder[i] = (struct rmt_encoder_t){.cfg = *cfg, .used = true};
      *ret = &s_encoder[i];
      return ESP_OK;
    }
  }
  return ESP_ERR_NO_MEM;
}

esp_err_t rmt_del_encoder(rmt_encoder_handle_t e) {
  e->used = false;
  return ESP_OK;
}

esp_err_t rmt_tx_register_event_callbacks(rmt_channel_handle_t ch, const rmt_tx_event_callbacks_t* cbs, void* ctx) {
  ch->done = cbs->on_trans_done;
  ch->ctx = ctx;
  return ESP_OK;
}

/** @brief A bit as the LED reads it, from how long the line is high. */
static uint8_t bit_of(rmt_symbol_word_t s) {
  TEST_ASSERT_TRUE(s.level0 == 1 && s.level1 == 0);
  TEST_ASSERT_EQUAL_UINT32(12, s.duration0 + s.duration1);
  TEST_ASSERT_TRUE(s.duration0 == 3 || s.duration0 == 7);
  return s.duration0 == 7;
}

esp_err_t rmt_transmit(rmt_channel_handle_t ch, rmt_encoder_handle_t e, const void* payload, size_t bytes,
                       const rmt_transmit_config_t* cfg) {
  TEST_ASSERT_EQUAL_INT(0, cfg->loop_count);
  fake_leds_t* leds = &g_leds[ch->gpio];
  TEST_ASSERT_TRUE(ch->enabled);
  TEST_ASSERT_FALSE_MESSAGE(leds->sending, "a picture is on its way already");
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(FAKE_RMT_BYTES, bytes);
  memset(leds->data, 0, sizeof leds->data);
  uint32_t written = 0;
  uint32_t room = ch->room;
  bool done = false;
  while (!done) {
    rmt_symbol_word_t out[512];
    const size_t n = e->cfg.callback(payload, bytes, written, room, out, &done, e->cfg.arg);
    if (n == 0) {
      TEST_ASSERT_LESS_THAN_UINT32(e->cfg.min_chunk_size, room);
      room += ch->room;  // the memory is refilled
      continue;
    }
    for (size_t i = 0; i < n && !done; i++) {
      leds->data[(written + i) / 8u] |= (uint8_t)(bit_of(out[i]) << (7u - (written + i) % 8u));
    }
    if (done) {
      TEST_ASSERT_TRUE(out[0].level0 == 0 && out[0].level1 == 0);
      TEST_ASSERT_GREATER_OR_EQUAL_UINT32(PAUSE_TICKS_MIN, out[0].duration0 + out[0].duration1);
    } else {
      written += (uint32_t)n;
      room -= (uint32_t)n;
    }
  }
  leds->bytes = written / 8u;
  leds->pictures++;
  leds->sending = true;
  if (g_rmt_quick) {
    fake_rmt_end(ch->gpio);
  }
  return ESP_OK;
}

void fake_rmt_end(uint8_t gpio) {
  g_leds[gpio].sending = false;
  for (uint32_t i = 0; i < CHANNELS; i++) {
    if (s_channel[i].blocks > 0 && s_channel[i].gpio == gpio) {
      const rmt_tx_done_event_data_t e = {0};
      s_channel[i].done(&s_channel[i], &e, s_channel[i].ctx);
    }
  }
}

esp_err_t rmt_tx_wait_all_done(rmt_channel_handle_t ch, int timeout_ms) {
  TEST_ASSERT_GREATER_THAN_INT(12, timeout_ms);  // the longest strip's picture
  if (g_leds[ch->gpio].sending) {
    fake_rmt_end(ch->gpio);
  }
  return ESP_OK;
}
