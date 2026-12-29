/**
 * @file sim_gpio.c
 * @brief The ESP's own pins: levels with their edge interrupts, PWM (LEDC) and the ADC. An input is the user's, or a
 * chip's that drives the line; an output is shown.
 */
#include <stdio.h>
#include <string.h>

#include "board_time.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_continuous.h"
#include "sim_i2c.h"
#include "soc/soc_caps.h"
#include "sys_device_driver.h"
#include "sys_io_driver.h"
#include "utils.h"

#define ESP_GPIO_TYPE 0x0040u
#define ADC_CODE_MAX  4095
#define ADC_FULL_MV   3300  // a 12-bit code over it, both ways: the calibration of a chip with a straight line
#define ADC_CHANNELS  SOC_ADC_CHANNEL_NUM(0)

/** @brief A pin. */
typedef struct {
  sim_ctl_t* ctl;       // its level, NULL while it is no digital pin
  bool output;          // the board drives it: `ctl` shows `level`
  volatile uint8_t level;
  volatile uint8_t edge;  // gpio_int_type_t
  gpio_isr_t handler;
  void* arg;
  sys_io_edges_t* edges;  // where the times of its edges go, NULL for nowhere
  gpio_int_type_t noted;  // which of them
} pin_t;

static pin_t s_pin[GPIO_NUM_MAX];
static portMUX_TYPE s_handlers = portMUX_INITIALIZER_UNLOCKED;  // a handler and its argument go together
static bool s_service;

/** @brief The ID of the board's GPIO device: the pins are shown as its own. SYS_DEVICE_ID_NONE while there is none. */
static uint8_t gpio_device(void) {
  for (uint8_t id = 0; id < SYS_DEVICE_COUNT; id++) {
    if (sim_device_type(id) == ESP_GPIO_TYPE) {
      return id;
    }
  }
  return SYS_DEVICE_ID_NONE;
}

/** @brief The interrupt of a pin: its handler, if it is still there. */
static void pin_interrupt(void* arg) {
  const pin_t* p = arg;
  portENTER_CRITICAL_ISR(&s_handlers);
  gpio_isr_t handler = p->handler;
  void* handler_arg = p->arg;
  portEXIT_CRITICAL_ISR(&s_handlers);
  if (handler != NULL && p->edge != GPIO_INTR_DISABLE) {
    handler(handler_arg);
  }
}

/** @brief A new level on an input: the edge the pin is armed for raises its interrupt. */
static void input_changed(void* ctx, sim_ctl_t* ctl) {
  pin_t* p = ctx;
  const uint8_t was = p->level;
  p->level = ctl->value != 0;
  if (was != p->level && (p->edge == GPIO_INTR_ANYEDGE || p->edge == (p->level ? GPIO_INTR_POSEDGE : GPIO_INTR_NEGEDGE))) {
    sim_interrupt(pin_interrupt, p);
  }
}

/** @brief A pin gets its direction: shown as an input to set or an output to see. */
static void set_up(gpio_num_t num, bool output, bool pulled_up) {
  static const char k_name[] = "GPIO";
  const uint8_t device = gpio_device();
  if (device == SYS_DEVICE_ID_NONE) {
    return;  // ESP-IDF's own pins, before the board has its GPIO device
  }
  pin_t* p = &s_pin[num];
  const sys_io_pin_t pin = {.device = device, .pin = (uint8_t)num};
  sim_lock();
  p->output = output;
  p->ctl = sim_pin(pin, false, k_name, output ? &sim_level_out : pulled_up ? &sim_level_in_high : &sim_level_in,
                   output ? NULL : input_changed, p);
  if (output) {
    p->ctl->value = p->level;
  } else {
    p->level = p->ctl->value != 0;
  }
  sim_unlock();
}

/* ---- GPIO ---- */

esp_err_t __wrap_gpio_config(const gpio_config_t* cfg) {
  for (int num = 0; num < GPIO_NUM_MAX; num++) {
    if (cfg->pin_bit_mask & (1ULL << num)) {
      s_pin[num].edge = cfg->intr_type;
      set_up((gpio_num_t)num, (cfg->mode & GPIO_MODE_DEF_OUTPUT) != 0, cfg->pull_up_en == GPIO_PULLUP_ENABLE);
    }
  }
  return ESP_OK;
}

esp_err_t __wrap_gpio_reset_pin(gpio_num_t num) {
  sim_lock();
  sim_ctl_hide(s_pin[num].ctl);
  s_pin[num].ctl = NULL;
  s_pin[num].edge = GPIO_INTR_DISABLE;
  s_pin[num].output = false;
  s_pin[num].level = 0;
  sim_unlock();
  return ESP_OK;
}

esp_err_t __wrap_gpio_set_level(gpio_num_t num, uint32_t level) {
  pin_t* p = &s_pin[num];
  if (p->ctl == NULL || p->output) {  // an input keeps the level of its line
    p->level = level != 0;
  }
  if (p->ctl != NULL && p->output) {
    sim_ctl_show(p->ctl, p->level);
  }
  return ESP_OK;
}

int __wrap_gpio_get_level(gpio_num_t num) {
  return s_pin[num].level;
}

esp_err_t __wrap_gpio_set_direction(gpio_num_t num, gpio_mode_t mode) {
  (void)num, (void)mode;  // a PWM pin: the channel shows it
  return ESP_OK;
}

esp_err_t __wrap_gpio_set_pull_mode(gpio_num_t num, gpio_pull_mode_t pull) {
  (void)num, (void)pull;
  return ESP_OK;
}

esp_err_t __wrap_gpio_set_intr_type(gpio_num_t num, gpio_int_type_t type) {
  s_pin[num].edge = type;
  return ESP_OK;
}

esp_err_t __wrap_gpio_install_isr_service(int flags) {
  (void)flags;
  const bool again = s_service;
  s_service = true;
  return again ? ESP_ERR_INVALID_STATE : ESP_OK;
}

esp_err_t __wrap_gpio_isr_handler_add(gpio_num_t num, gpio_isr_t handler, void* arg) {
  portENTER_CRITICAL(&s_handlers);
  s_pin[num].handler = handler;
  s_pin[num].arg = arg;
  portEXIT_CRITICAL(&s_handlers);
  return ESP_OK;
}

esp_err_t __wrap_gpio_isr_handler_remove(gpio_num_t num) {
  return __wrap_gpio_isr_handler_add(num, NULL, NULL);
}

/* ---- The GPIO device's own way to the register (esp_gpio_fast.c) ---- */

void __wrap_esp_gpio_fast_low(void* pin) {
  (void)__wrap_gpio_set_level((gpio_num_t)(uintptr_t)pin, 0);
}

void __wrap_esp_gpio_fast_high(void* pin) {
  (void)__wrap_gpio_set_level((gpio_num_t)(uintptr_t)pin, 1);
}

/* ---- A pin on time (esp_gpio_fast.c) ---- */

/** @brief An edge of a pin at a time: noted if the board wants it. Under the lock. */
static void note_edge(const pin_t* p, bool high, uint32_t at_us) {
  sys_io_edges_t* e = p->edges;
  if (e != NULL && e->count < e->max && (p->noted == GPIO_INTR_ANYEDGE || p->noted == (high ? GPIO_INTR_POSEDGE : GPIO_INTR_NEGEDGE))) {
    e->us[e->count] = at_us;
    e->count = (uint16_t)(e->count + 1u);
  }
}

err_h __wrap_esp_gpio_edges(uint8_t pin, gpio_int_type_t type, sys_io_edges_t* edges) {
  sim_lock();
  s_pin[pin].edges = edges;
  s_pin[pin].noted = type;
  if (edges != NULL) {
    edges->count = 0;
  }
  sim_unlock();
  return NULL;
}

bool __wrap_esp_gpio_pulse(uint8_t pin, const io_pulse_args_t* pulse) {
  const sys_io_pin_t at = {.device = gpio_device(), .pin = pin};
  const uint32_t start = (uint32_t)board_time_uptime_us();
  board_time_delay_us(pulse->drive_us);
  sim_lock();
  note_edge(&s_pin[pin], pulse->level != 0, start);
  note_edge(&s_pin[pin], pulse->level == 0, start + pulse->drive_us);
  const bool high = sim_part_pulse(at, pulse);
  sim_unlock();
  return high;
}

void sim_pin_edges(sys_io_pin_t pin, bool first, const uint16_t* gaps_us, size_t n) {
  if (!sys_io_pin_valid(pin) || pin.device != gpio_device()) {
    return;
  }
  sim_lock();
  uint32_t at = (uint32_t)board_time_uptime_us();
  for (size_t i = 0; i < n; i++) {
    at += gaps_us[i];
    note_edge(&s_pin[pin.pin], (i % 2 == 0) == first, at);
  }
  sim_unlock();
}

/* ---- LEDC: the duty and the frequency of a pin ---- */

static struct {
  uint32_t frequency_Hz[SOC_LEDC_TIMER_NUM];
  uint8_t bits[SOC_LEDC_TIMER_NUM];
  struct {
    sim_ctl_t* duty;
    sim_ctl_t* frequency;
    uint32_t count;  // the duty, in the timer's counts
    uint8_t timer;
  } channel[SOC_LEDC_CHANNEL_NUM];
} s_ledc;

/** @brief Shows a channel's output as it is now. */
static void pwm_show(uint8_t ch) {
  const uint8_t t = s_ledc.channel[ch].timer;
  if (s_ledc.channel[ch].duty != NULL) {
    sim_ctl_show(s_ledc.channel[ch].duty,
                 (int32_t)(((uint64_t)s_ledc.channel[ch].count * 1000u + (1u << s_ledc.bits[t]) / 2u) >> s_ledc.bits[t]));
    sim_ctl_show(s_ledc.channel[ch].frequency, (int32_t)s_ledc.frequency_Hz[t]);
  }
}

esp_err_t __wrap_ledc_timer_config(const ledc_timer_config_t* cfg) {
  if (!cfg->deconfigure) {
    s_ledc.frequency_Hz[cfg->timer_num] = cfg->freq_hz;
    s_ledc.bits[cfg->timer_num] = (uint8_t)cfg->duty_resolution;
  }
  return ESP_OK;
}

esp_err_t __wrap_ledc_channel_config(const ledc_channel_config_t* cfg) {
  const uint8_t ch = (uint8_t)cfg->channel;
  sim_lock();
  if (cfg->deconfigure) {
    sim_ctl_hide(s_ledc.channel[ch].duty);
    sim_ctl_hide(s_ledc.channel[ch].frequency);
    s_ledc.channel[ch].duty = NULL;
  } else {
    const uint8_t device = gpio_device();
    s_ledc.channel[ch].duty = sim_ctl_n(device, "duty", "GPIO", (unsigned)cfg->gpio_num, &sim_duty, NULL, NULL);
    s_ledc.channel[ch].frequency =
        sim_ctl_n(device, "frequency", "GPIO", (unsigned)cfg->gpio_num, &sim_frequency, NULL, NULL);
    s_ledc.channel[ch].timer = (uint8_t)cfg->timer_sel;
    s_ledc.channel[ch].count = cfg->duty;
    pwm_show(ch);
  }
  sim_unlock();
  return ESP_OK;
}

esp_err_t __wrap_ledc_bind_channel_timer(ledc_mode_t mode, ledc_channel_t ch, ledc_timer_t timer) {
  (void)mode;
  s_ledc.channel[ch].timer = (uint8_t)timer;
  return ESP_OK;
}

esp_err_t __wrap_ledc_set_duty(ledc_mode_t mode, ledc_channel_t ch, uint32_t duty) {
  (void)mode;
  const uint8_t bits = s_ledc.bits[s_ledc.channel[ch].timer];
  const bool overflow = bits == SOC_LEDC_TIMER_BIT_WIDTH && duty >= 1u << bits;  // as the chip's counter does
  s_ledc.channel[ch].count = overflow ? 0 : duty;
  return ESP_OK;
}

esp_err_t __wrap_ledc_update_duty(ledc_mode_t mode, ledc_channel_t ch) {
  (void)mode;
  pwm_show((uint8_t)ch);
  return ESP_OK;
}

esp_err_t __wrap_ledc_stop(ledc_mode_t mode, ledc_channel_t ch, uint32_t idle) {
  (void)idle;
  s_ledc.channel[ch].count = 0;
  return __wrap_ledc_update_duty(mode, ch);
}

esp_err_t __wrap_ledc_timer_pause(ledc_mode_t mode, ledc_timer_t timer) {
  (void)mode, (void)timer;
  return ESP_OK;
}

/* ---- ADC: one conversion over the pins in ADC mode ---- */

static struct {
  sim_ctl_t* ctl[ADC_CHANNELS];  // the voltage of a channel's pin
  uint8_t pattern[ADC_CHANNELS];
  uint8_t count;                 // channels in `pattern`
  uint8_t next;
  bool running;
} s_adc;

/** @brief The one handle: the driver only passes it back. */
#define ADC_HANDLE ((adc_continuous_handle_t)&s_adc)

esp_err_t __wrap_adc_continuous_new_handle(const adc_continuous_handle_cfg_t* cfg, adc_continuous_handle_t* out) {
  (void)cfg;
  *out = ADC_HANDLE;
  return ESP_OK;
}

/** @brief The channels to convert. The driver makes the conversion anew for every change, so it also tells which pins left. */
esp_err_t __wrap_adc_continuous_config(adc_continuous_handle_t handle, const adc_continuous_config_t* cfg) {
  static const sim_desc_t k_voltage = {SIM_INPUT, "V", 1000, 0, ADC_FULL_MV, 0};
  (void)handle;
  s_adc.count = (uint8_t)cfg->pattern_num;
  s_adc.next = 0;
  for (uint8_t i = 0; i < s_adc.count; i++) {
    const uint8_t ch = cfg->adc_pattern[i].channel;
    int num = 0;
    s_adc.pattern[i] = ch;
    ESP_ERROR_CHECK(adc_continuous_channel_to_io(ADC_UNIT_1, (adc_channel_t)ch, &num));
    s_adc.ctl[ch] = sim_pin((sys_io_pin_t){.device = gpio_device(), .pin = (uint8_t)num}, true, "GPIO", &k_voltage, NULL,
                            NULL);
  }
  return ESP_OK;
}

esp_err_t __wrap_adc_continuous_start(adc_continuous_handle_t handle) {
  (void)handle;
  s_adc.running = true;
  return ESP_OK;
}

esp_err_t __wrap_adc_continuous_stop(adc_continuous_handle_t handle) {
  (void)handle;
  s_adc.running = false;
  return ESP_OK;
}

esp_err_t __wrap_adc_continuous_deinit(adc_continuous_handle_t handle) {
  (void)handle;
  s_adc.running = false;
  for (uint8_t ch = 0; ch < ADC_CHANNELS; ch++) {
    sim_ctl_hide(s_adc.ctl[ch]);
    s_adc.ctl[ch] = NULL;
  }
  s_adc.count = 0;
  return ESP_OK;
}

/** @brief One frame: the channels of the pattern in turn, as the chip writes them (the ESP32 TYPE1, the ESP32-S3 TYPE2). */
esp_err_t __wrap_adc_continuous_read(adc_continuous_handle_t handle, uint8_t* buf, uint32_t max, uint32_t* out_len,
                                     uint32_t ticks) {
  (void)handle, (void)ticks;
  uint32_t len = 0;
  for (; s_adc.running && s_adc.count > 0 && len + SOC_ADC_DIGI_RESULT_BYTES <= max; len += SOC_ADC_DIGI_RESULT_BYTES) {
    const uint8_t ch = s_adc.pattern[s_adc.next];
    const int32_t code = (s_adc.ctl[ch]->value * ADC_CODE_MAX + ADC_FULL_MV / 2) / ADC_FULL_MV;
#if CONFIG_IDF_TARGET_ESP32
    const adc_digi_output_data_t sample = {.type1 = {.data = (uint16_t)code, .channel = ch}};
#else
    const adc_digi_output_data_t sample = {.type2 = {.data = (uint32_t)code, .channel = ch, .unit = 0}};
#endif
    memcpy(buf + len, &sample, SOC_ADC_DIGI_RESULT_BYTES);
    s_adc.next = (uint8_t)((s_adc.next + 1u) % s_adc.count);
  }
  *out_len = len;
  return len > 0 ? ESP_OK : ESP_ERR_TIMEOUT;
}

/* The chip's calibration scheme: the ESP32 has the line, the ESP32-S3 the curve. */
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
#define cali_config_t             adc_cali_curve_fitting_config_t
#define __wrap_adc_cali_create    __wrap_adc_cali_create_scheme_curve_fitting
#define __wrap_adc_cali_delete    __wrap_adc_cali_delete_scheme_curve_fitting
#else
#define cali_config_t             adc_cali_line_fitting_config_t
#define __wrap_adc_cali_create    __wrap_adc_cali_create_scheme_line_fitting
#define __wrap_adc_cali_delete    __wrap_adc_cali_delete_scheme_line_fitting
#endif

esp_err_t __wrap_adc_cali_create(const cali_config_t* cfg, adc_cali_handle_t* out) {
  (void)cfg;
  *out = (adc_cali_handle_t)&s_adc;
  return ESP_OK;
}

esp_err_t __wrap_adc_cali_delete(adc_cali_handle_t handle) {
  (void)handle;
  return ESP_OK;
}

esp_err_t __wrap_adc_cali_raw_to_voltage(adc_cali_handle_t handle, int raw, int* mV) {
  (void)handle;
  *mV = (raw * ADC_FULL_MV + ADC_CODE_MAX / 2) / ADC_CODE_MAX;
  return ESP_OK;
}
