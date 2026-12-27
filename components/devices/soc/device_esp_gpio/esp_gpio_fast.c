/**
 * @file esp_gpio_fast.c
 * @brief A pin written straight in its register, and on time (esp_gpio.h, "Fast and on time"): what is too fast for the ops of the
 * device, an exact pulse, and when a pin's edges were.
 */
#include "board_time.h"
#include "driver/gpio.h"
#include "errors_esp.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"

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

err_h esp_gpio_edges(uint8_t pin, gpio_int_type_t type, sys_io_edges_t* edges) {
  const gpio_num_t num = (gpio_num_t)pin;
  set_edges(pin, NULL);
  err_h err = ERR_ESP(gpio_isr_handler_remove(num));
  ERR_KEEP_FIRST(err, ERR_ESP(gpio_set_intr_type(num, GPIO_INTR_DISABLE)));
  if (edges == NULL || err != NULL) {
    return err;
  }
  edges->count = 0;
  set_edges(pin, edges);
  err = ERR_ESP(gpio_set_intr_type(num, type));
  if (err == NULL) {
    err = ERR_ESP(gpio_isr_handler_add(num, edge_isr, (void*)(uintptr_t)pin));
  }
  if (err != NULL) {
    set_edges(pin, NULL);
  }
  return err;
}
