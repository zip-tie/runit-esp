/**
 * @file esp_gpio_pwm.c
 * @brief PWM of the ESP's pins on LEDC: the channel and timer pools (esp_gpio.h, "PWM").
 */
#include "driver/ledc.h"
#include "errors_esp.h"
#include "esp_gpio.h"
#include "kconfig/device_esp_gpio.h"

#define PWM_MODE LEDC_LOW_SPEED_MODE

#define TIMER_MASK   CONFIG_ESP_GPIO_PWM_TIMER_MASK
#define CHANNEL_MASK CONFIG_ESP_GPIO_PWM_CHANNEL_MASK
#define TIMERS       ((uint8_t)__builtin_popcount(TIMER_MASK))  // for the errors' payloads
#define CHANNELS     ((uint8_t)__builtin_popcount(CHANNEL_MASK))

_Static_assert((TIMER_MASK >> SOC_LEDC_TIMER_NUM) == 0, "PWM timer mask names a timer this chip doesn't have");
_Static_assert((CHANNEL_MASK >> SOC_LEDC_CHANNEL_NUM) == 0, "PWM channel mask names a channel this chip doesn't have");

/** @brief The LEDC timers and channels in use, shared by every PWM pin. Under the pins' lock. */
static struct {
  struct {
    uint32_t frequency_Hz;
    uint8_t bits;   // duty resolution
    uint8_t users;  // 0: free (not configured)
  } timer[SOC_LEDC_TIMER_NUM];
  uint32_t channels_used;  // bit per LEDC channel
} s_pwm;

/** @brief The finest resolution used: one bit under the timer's. At the timer's own, a duty of 2^bits (always on) does not
 * fit and overflows the counter (ESP-IDF, "LEDC: Change PWM duty cycle"). It is still finer than the contract's 12 bits. */
#define MAX_BITS (SOC_LEDC_TIMER_BIT_WIDTH - 1)
_Static_assert((1u << MAX_BITS) > IO_PWM_DUTY_MAX, "a contract step is at least one count");

/**
 * @brief The finest duty resolution the clock gives at a frequency (the divider stays >= 1).
 * @param frequency_Hz The frequency, in Hz.
 * @return The resolution in bits, at most MAX_BITS.
 */
static uint8_t resolution_bits(uint32_t frequency_Hz) {
  uint8_t bits = 0;
  while (bits < MAX_BITS && ((uint64_t)frequency_Hz << (bits + 1)) <= ESP_GPIO_PWM_SRC_CLK_HZ) {
    bits++;
  }
  return bits;
}

/**
 * @brief Maps a contract duty to timer counts, rounded to the nearest. IO_PWM_DUTY_MAX gives 2^bits (always on).
 * @param duty The duty, 0..IO_PWM_DUTY_MAX.
 * @param bits The timer's duty resolution.
 * @return The counts.
 */
static uint32_t hw_duty(uint16_t duty, uint8_t bits) {
  return (uint32_t)((((uint64_t)duty << bits) + IO_PWM_DUTY_MAX / 2) / IO_PWM_DUTY_MAX);
}

/**
 * @brief Finds a timer from TIMER_MASK: one in use at a frequency, or one that is free.
 * @param in_use true to find a timer in use at `frequency_Hz`, false to find a free timer.
 * @param frequency_Hz The frequency, in Hz (used when `in_use`).
 * @return The timer, or ESP_GPIO_PWM_TIMER_NONE when none matches.
 */
static uint8_t find_timer(bool in_use, uint32_t frequency_Hz) {
  for (uint8_t t = 0; t < SOC_LEDC_TIMER_NUM; t++) {
    if (!(TIMER_MASK & (1u << t))) {
      continue;  // kept for another LEDC user
    }
    const bool match = in_use ? s_pwm.timer[t].users && s_pwm.timer[t].frequency_Hz == frequency_Hz
                              : !s_pwm.timer[t].users;
    if (match) {
      return t;
    }
  }
  return ESP_GPIO_PWM_TIMER_NONE;
}

/**
 * @brief Configures timer t at a frequency, with the finest resolution the clock gives there, and records it. Its users
 * are kept by the caller.
 * @param t The timer.
 * @param frequency_Hz The frequency, in Hz.
 * @return NULL, or the LEDC error.
 */
static err_h timer_start(uint8_t t, uint32_t frequency_Hz) {
  const uint8_t bits = resolution_bits(frequency_Hz);
  const ledc_timer_config_t cfg = {
      .speed_mode = PWM_MODE,
      .duty_resolution = (ledc_timer_bit_t)bits,
      .timer_num = (ledc_timer_t)t,
      .freq_hz = frequency_Hz,
      .clk_cfg = LEDC_USE_APB_CLK,
  };
  ERR_TRY_ESP(ledc_timer_config(&cfg));
  s_pwm.timer[t].frequency_Hz = frequency_Hz;
  s_pwm.timer[t].bits = bits;
  return NULL;
}

/**
 * @brief Pauses and deconfigures timer t once nothing uses it (the driver wants a pause first), and clears its record.
 * Every step runs.
 * @param t The timer.
 * @return The first LEDC error, or NULL.
 */
static err_h timer_stop(uint8_t t) {
  err_h err = ERR_ESP(ledc_timer_pause(PWM_MODE, (ledc_timer_t)t));
  const ledc_timer_config_t cfg = {.speed_mode = PWM_MODE, .timer_num = (ledc_timer_t)t, .deconfigure = true};
  ERR_KEEP_FIRST(err, ERR_ESP(ledc_timer_config(&cfg)));
  s_pwm.timer[t].frequency_Hz = 0;
  s_pwm.timer[t].users = 0;
  return err;
}

/**
 * @brief Drops one user of timer t. The last user stops the timer.
 * @param t The timer.
 * @return NULL, or the error of timer_stop.
 */
static err_h timer_drop(uint8_t t) {
  return --s_pwm.timer[t].users ? NULL : timer_stop(t);
}

/**
 * @brief Writes the pin's duty to its channel, scaled to the timer's resolution, and updates the output.
 * @param p The pin's PWM state.
 * @param t The timer the channel runs on.
 * @return NULL, or the LEDC error.
 */
static err_h channel_write_duty(const esp_gpio_pwm_t* p, uint8_t t) {
  ERR_TRY_ESP(ledc_set_duty(PWM_MODE, (ledc_channel_t)p->channel, hw_duty(p->duty, s_pwm.timer[t].bits)));
  return ERR_ESP(ledc_update_duty(PWM_MODE, (ledc_channel_t)p->channel));
}

/**
 * @brief Routes the pin's channel to timer t at the pin's duty. The first bind configures the channel and takes the
 * pin; a move only switches the timer, since configuring again would reserve a pin LEDC already holds.
 * @param pin The pin.
 * @param t The timer.
 * @return NULL, or the LEDC error.
 */
static err_h channel_bind(const esp_gpio_pin_t* pin, uint8_t t) {
  const esp_gpio_pwm_t* p = &pin->hw.pwm;
  if (p->timer != ESP_GPIO_PWM_TIMER_NONE) {
    ERR_TRY_ESP(ledc_bind_channel_timer(PWM_MODE, (ledc_channel_t)p->channel, (ledc_timer_t)t));
    return channel_write_duty(p, t);
  }
  const ledc_channel_config_t cfg = {
      .gpio_num = pin->io_num,
      .speed_mode = PWM_MODE,
      .channel = (ledc_channel_t)p->channel,
      .timer_sel = (ledc_timer_t)t,
      .duty = hw_duty(p->duty, s_pwm.timer[t].bits),
      .hpoint = 0,
  };
  return ERR_ESP(ledc_channel_config(&cfg));
}

err_h esp_gpio_pwm_claim(esp_gpio_pin_t* pin) {
  for (uint8_t ch = 0; ch < SOC_LEDC_CHANNEL_NUM; ch++) {
    if (!(CHANNEL_MASK & (1u << ch)) || (s_pwm.channels_used & (1u << ch))) {
      continue;
    }
    s_pwm.channels_used |= 1u << ch;
    pin->hw.pwm = (esp_gpio_pwm_t){.channel = ch, .timer = ESP_GPIO_PWM_TIMER_NONE};
    return NULL;
  }
  return ERR_NEW(ERR_IO_PWM_CHANNELS_EXHAUSTED, .id = esp_gpio_device_id(), .pin = pin->io_num,
                 .channels = CHANNELS);
}

err_h esp_gpio_pwm_set_frequency(esp_gpio_pin_t* pin, uint32_t frequency_Hz) {
  esp_gpio_pwm_t* p = &pin->hw.pwm;
  const uint8_t own = p->timer;
  if (own != ESP_GPIO_PWM_TIMER_NONE && s_pwm.timer[own].frequency_Hz == frequency_Hz) {
    return NULL;
  }

  uint8_t target = find_timer(true, frequency_Hz);
  if (target == ESP_GPIO_PWM_TIMER_NONE && own != ESP_GPIO_PWM_TIMER_NONE && s_pwm.timer[own].users == 1) {
    // No other pin on this timer: retuned in place, the duty rescaled to the new resolution.
    ERR_TRY(timer_start(own, frequency_Hz));
    p->frequency_Hz = frequency_Hz;
    return channel_write_duty(p, own);
  }

  const bool fresh = target == ESP_GPIO_PWM_TIMER_NONE;
  if (fresh) {
    target = find_timer(false, 0);
    ERR_CHECK(target != ESP_GPIO_PWM_TIMER_NONE, ERR_IO_PWM_TIMERS_EXHAUSTED, .id = esp_gpio_device_id(),
              .pin = pin->io_num, .timers = TIMERS, .frequency_Hz = frequency_Hz);
    ERR_TRY(timer_start(target, frequency_Hz));
  }
  err_h err = channel_bind(pin, target);
  if (err != NULL) {
    if (fresh) {
      ERR_KEEP_FIRST(err, timer_stop(target));  // the bind's error is the one reported
    }
    return err;
  }
  s_pwm.timer[target].users++;
  p->timer = target;
  p->frequency_Hz = frequency_Hz;
  return own != ESP_GPIO_PWM_TIMER_NONE ? timer_drop(own) : NULL;
}

err_h esp_gpio_pwm_set_duty(esp_gpio_pin_t* pin, uint16_t duty) {
  esp_gpio_pwm_t* p = &pin->hw.pwm;
  const uint16_t previous = p->duty;
  p->duty = duty;
  if (p->timer != ESP_GPIO_PWM_TIMER_NONE) {
    return channel_write_duty(p, p->timer);
  }
  // The first write without a frequency: bound at the default one (the bind applies the duty).
  const err_h err = esp_gpio_pwm_set_frequency(pin, CONFIG_ESP_GPIO_PWM_DEFAULT_FREQ_HZ);
  if (err != NULL) {
    p->duty = previous;
  }
  return err;
}

err_h esp_gpio_pwm_release(esp_gpio_pin_t* pin) {
  esp_gpio_pwm_t* p = &pin->hw.pwm;
  err_h err = NULL;
  if (p->timer != ESP_GPIO_PWM_TIMER_NONE) {
    ERR_KEEP_FIRST(err, ERR_ESP(ledc_stop(PWM_MODE, (ledc_channel_t)p->channel, 0)));
    const ledc_channel_config_t cfg = {.speed_mode = PWM_MODE, .channel = (ledc_channel_t)p->channel,
                                       .deconfigure = true};
    ERR_KEEP_FIRST(err, ERR_ESP(ledc_channel_config(&cfg)));
    ERR_KEEP_FIRST(err, timer_drop(p->timer));
    p->timer = ESP_GPIO_PWM_TIMER_NONE;
  }
  s_pwm.channels_used &= ~(1u << p->channel);
  return err;
}
