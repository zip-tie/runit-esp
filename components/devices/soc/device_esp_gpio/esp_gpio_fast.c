/**
 * @file esp_gpio_fast.c
 * @brief A pin written straight in its register, and on time (esp_gpio.h, "Fast and on time"): what is too fast for the ops of the
 * device, an exact pulse, and when a pin's edges were.
 */
#include "board_time.h"
#include "driver/gpio.h"
#include "driver/rmt_rx.h"
#include "errors_esp.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_gpio.h"
#include "esp_gpio_frame.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"
#include "soc/soc_caps.h"

void IRAM_ATTR esp_gpio_fast_low(void* pin) {
  gpio_ll_set_level(&GPIO, (gpio_num_t)(uintptr_t)pin, 0u);
}

void IRAM_ATTR esp_gpio_fast_high(void* pin) {
  gpio_ll_set_level(&GPIO, (gpio_num_t)(uintptr_t)pin, 1u);
}

/* ---- An exact pulse ---- */

/** @brief The end of a long pulse that runs with the interrupts off. */
#define EXACT_US 50u
/** @brief A pulse up to this is exact from its start. */
#define SHORT_US 100u

static portMUX_TYPE s_pulse = portMUX_INITIALIZER_UNLOCKED;

/** @brief Waits until `us` after `start`, by the counter of this core: the interrupts are off, so the task stays on it. */
static inline void IRAM_ATTR wait_until(uint32_t start, uint32_t us) {
  const uint32_t cycles = us * esp_rom_get_cpu_ticks_per_us();
  while (esp_cpu_get_cycle_count() - start < cycles) {
  }
}

bool IRAM_ATTR esp_gpio_pulse(uint8_t pin, const io_pulse_args_t* p) {
  uint32_t left = p->drive_us;
  if (left > SHORT_US) {
    const int64_t end = esp_timer_get_time() + left;
    gpio_ll_set_level(&GPIO, (gpio_num_t)pin, p->level);
    while (end - esp_timer_get_time() > (int64_t)EXACT_US) {
    }
    portENTER_CRITICAL(&s_pulse);
    const int64_t rest = end - esp_timer_get_time();
    left = rest > 0 ? (uint32_t)rest : 0;  // another task had the core over the end
  } else {
    portENTER_CRITICAL(&s_pulse);
    gpio_ll_set_level(&GPIO, (gpio_num_t)pin, p->level);
  }
  const uint32_t start = esp_cpu_get_cycle_count();
  wait_until(start, left);
  gpio_ll_set_level(&GPIO, (gpio_num_t)pin, p->level == 0);
  if (p->sample_us != 0) {
    wait_until(start, left + p->sample_us - p->drive_us);
  }
  const bool high = gpio_ll_get_level(&GPIO, (gpio_num_t)pin) != 0;
  portEXIT_CRITICAL(&s_pulse);
  return high;
}

/* ---- When the edges were ---- */

/** @brief Where the edges of each pin go. The lock is around the write and the change, so nothing is written after a change. */
static sys_io_edges_t* s_edges[GPIO_NUM_MAX];
static portMUX_TYPE s_edges_lock = portMUX_INITIALIZER_UNLOCKED;

/** @brief The interrupt of a pin whose edges are timed; `arg` is the GPIO number. */
static void edge_isr(void* arg) {
  const uint32_t now_us = (uint32_t)board_time_uptime_us();
  portENTER_CRITICAL_ISR(&s_edges_lock);
  sys_io_edges_t* e = s_edges[(uintptr_t)arg];
  if (e != NULL && e->count < e->max) {
    e->us[e->count] = now_us;
    e->count = (uint16_t)(e->count + 1u);
  }
  portEXIT_CRITICAL_ISR(&s_edges_lock);
}

static void set_edges(uint8_t pin, sys_io_edges_t* edges) {
  portENTER_CRITICAL(&s_edges_lock);
  s_edges[pin] = edges;
  portEXIT_CRITICAL(&s_edges_lock);
}

/** @brief An RMT receiver on a pin, for a frame. In internal memory: its interrupt fills `words`. */
typedef struct {
  rmt_channel_handle_t channel;
  uint32_t words[SYS_IO_FRAME_EDGES / 2u + 1u];
} receiver_t;

_Static_assert(sizeof(((receiver_t*)0)->words) <= SOC_RMT_MEM_WORDS_PER_CHANNEL * sizeof(uint32_t), "a frame fits a receiver");

static receiver_t* s_receivers[GPIO_NUM_MAX];  // under the device's mutex, as esp_gpio_edges()

/** @brief The frame is over (the RMT's interrupt); `arg` is the GPIO number. */
static bool frame_isr(rmt_channel_handle_t channel, const rmt_rx_done_event_data_t* got, void* arg) {
  (void)channel;
  const uint32_t now_us = (uint32_t)board_time_uptime_us();
  portENTER_CRITICAL_ISR(&s_edges_lock);
  sys_io_edges_t* e = s_edges[(uintptr_t)arg];
  if (e != NULL) {
    esp_gpio_frame_edges(&got->received_symbols[0].val, got->num_symbols, now_us, e);
  }
  portEXIT_CRITICAL_ISR(&s_edges_lock);
  return false;
}

static void drop_receiver(uint8_t pin) {
  receiver_t* r = s_receivers[pin];
  s_receivers[pin] = NULL;
  if (r != NULL) {
    if (r->channel != NULL) {
      (void)rmt_disable(r->channel);  // an error: it was not enabled
      (void)rmt_del_channel(r->channel);
    }
    heap_caps_free(r);
  }
}

/** @brief Starts a receiver on the pin, whose mode stays. @return false when there is none free. */
static bool take_receiver(uint8_t pin, uint16_t frame_us) {
  receiver_t* r = heap_caps_calloc(1, sizeof(*r), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (r == NULL) {
    return false;
  }
  s_receivers[pin] = r;
  const rmt_rx_channel_config_t cfg = {
      .gpio_num = (gpio_num_t)pin,
      .clk_src = RMT_CLK_SRC_DEFAULT,
      .resolution_hz = 1000000u,
      .mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL,
  };
  const rmt_rx_event_callbacks_t done = {.on_recv_done = frame_isr};
  const rmt_receive_config_t frame = {.signal_range_min_ns = 1000u, .signal_range_max_ns = frame_us * 1000u};
  if (rmt_new_rx_channel(&cfg, &r->channel) == ESP_OK &&
      rmt_rx_register_event_callbacks(r->channel, &done, (void*)(uintptr_t)pin) == ESP_OK && rmt_enable(r->channel) == ESP_OK &&
      rmt_receive(r->channel, r->words, sizeof(r->words), &frame) == ESP_OK) {
    return true;
  }
  drop_receiver(pin);
  return false;
}

err_h esp_gpio_edges(uint8_t pin, gpio_int_type_t type, sys_io_edges_t* edges) {
  const gpio_num_t num = (gpio_num_t)pin;
  set_edges(pin, NULL);
  drop_receiver(pin);
  err_h err = ERR_ESP(gpio_isr_handler_remove(num));
  ERR_KEEP_FIRST(err, ERR_ESP(gpio_set_intr_type(num, GPIO_INTR_DISABLE)));
  if (edges == NULL || err != NULL) {
    return err;
  }
  edges->count = 0;
  set_edges(pin, edges);
  if (edges->frame_us != 0 && take_receiver(pin, edges->frame_us)) {
    return NULL;
  }
  err = ERR_ESP(gpio_set_intr_type(num, type));
  if (err == NULL) {
    err = ERR_ESP(gpio_isr_handler_add(num, edge_isr, (void*)(uintptr_t)pin));
  }
  if (err != NULL) {
    set_edges(pin, NULL);
  }
  return err;
}
