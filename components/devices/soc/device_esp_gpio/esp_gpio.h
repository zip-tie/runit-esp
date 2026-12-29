/**
 * @file esp_gpio.h
 * @brief The ESP SoC's pins as one device, private to this component: shared by the driver (device_esp_gpio.c), its PWM
 * (esp_gpio_pwm.c) and its ADC task (esp_gpio_adc.c). The pins' state is a static table, not the driver's struct: the
 * pin ISR and the ADC task read it too.
 */

#pragma once

#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "freertos/FreeRTOS.h"
#include "sys_io_contract.h"

/* ----------------------------------------------------------------------------
 * A pin
 * ------------------------------------------------------------------------- */

/** @brief An ADC pin: its ADC1 channel and the ADC task's reading. */
typedef struct {
  adc_channel_t channel;          /**< Set by MODE */
  adc_cali_handle_t cali_handle;  /**< raw -> mV */
  uint16_t last_mV;               /**< The latest reading: what VOLTAGE answers */
  bool alert_active;              /**< The armed condition fired; cleared once the reading is back past the hysteresis */
  uint16_t past_count;            /**< Readings in a row meeting the condition (event_counter_threshold) */
} esp_gpio_adc_t;

/** @brief A PWM pin. Duty is on the contract's scale (0..IO_PWM_DUTY_MAX), whatever resolution its timer runs at. */
typedef struct {
  uint32_t frequency_Hz;  /**< Of the pin's timer; 0 until one is bound */
  uint16_t duty;          /**< Applied */
  uint8_t channel;        /**< LEDC channel, reserved by MODE */
  uint8_t timer;          /**< LEDC timer, ESP_GPIO_PWM_TIMER_NONE until the first frequency or duty */
  uint16_t saved_duty;    /**< The duty to bring back after a suspend */
} esp_gpio_pwm_t;

/** @brief One configured pin. */
typedef struct {
  uint8_t io_num;          /**< The GPIO number (the pin's index) */
  sys_io_mode_e pin_mode;  /**< The mode it was configured in (MODE) */
  union {
    esp_gpio_adc_t adc;    /**< State of an ADC pin */
    esp_gpio_pwm_t pwm;    /**< State of a PWM pin */
  } hw;
  bool suspended;          /**< Made safe by SUSPEND: PWM at 0, push-pull low, open-drain released */
  bool saved_level;        /**< The output level to bring back after a suspend */
  sys_io_intr_cfg_t intr;  /**< INTR: edges (the ISR) on a digital pin, thresholds (the ADC task) on an ADC pin */
  uint64_t last_isr_us;    /**< Time of the last edge let through, for the debounce */
  uint8_t told_level;      /**< The level the last published edge told of (both edges, debounced) */
  bool edges;              /**< Its interrupt notes the edges for EDGES */
  bool unsettled;          /**< An edge fell into the debounce window: the level is looked at again after it */
} esp_gpio_pin_t;

/**
 * @brief The pin's state if it is configured, else NULL. Needs the lock of the pins held (esp_gpio_lock); an op of the
 * device needs it only to use more than the pin's mode.
 * @param[in] pin GPIO number
 * @return The pin's state, or NULL
 */
esp_gpio_pin_t* esp_gpio_pin(uint8_t pin);

/**
 * @brief Publishes the level of each debounced switch (both edges) that ended on another level than the last edge told
 * of, once its debounce window is over. Called by the task of the pins; takes the lock of the pins itself.
 */
void esp_gpio_settle_edges(void);

/**
 * @brief Takes the lock of the pins, against the ADC task and the ISR's readers. Waits until it is taken. The device's
 * ops are serialized by the registry already. Never held while waiting for the ADC's own lock.
 */
void esp_gpio_lock(void);

/**
 * @brief Takes the lock of the pins, waiting up to `ticks`.
 * @param[in] ticks How long to wait (FreeRTOS ticks)
 * @return true when the lock was taken
 */
bool esp_gpio_try_lock(TickType_t ticks);

/** @brief Releases the lock of the pins (taken by esp_gpio_lock or esp_gpio_try_lock). */
void esp_gpio_unlock(void);

/**
 * @brief The device's ID: the source of its pin events and the `id` of its errors (the ISR and the ADC task have no
 * struct).
 * @return The ID, SYS_DEVICE_ID_NONE while there is no device
 */
uint8_t esp_gpio_device_id(void);

/* ----------------------------------------------------------------------------
 * Fast and on time (esp_gpio_fast.c)
 *
 * Every function is called from another file, so the simulated board takes them over at link time (tests/qemu).
 * ------------------------------------------------------------------------- */

/**
 * @brief Drives an output pin low (FAST_DRIVE's answer). In IRAM: also from an ISR while the flash is written.
 * @param[in] pin The GPIO number, cast to a pointer
 */
void esp_gpio_fast_low(void* pin);

/**
 * @brief Drives an output pin high (FAST_DRIVE's answer). In IRAM: also from an ISR while the flash is written.
 * @param[in] pin The GPIO number, cast to a pointer
 */
void esp_gpio_fast_high(void* pin);

/**
 * @brief One pulse on an output pin (PULSE): the interrupts are off from 50 us before its end, or from its start when it is short,
 * until the pin was looked at. Waits until then.
 * @param[in] pin   GPIO number, a digital output
 * @param[in] pulse The pulse, its times checked by the caller
 * @return The pin's level at `sample_us`, or at the pulse's end
 */
bool esp_gpio_pulse(uint8_t pin, const io_pulse_args_t* pulse);

/**
 * @brief Notes the edges of a digital pin in `edges` from now on (EDGES), in place of what its interrupt did before. A frame
 * (`frame_us`) is timed by an RMT receiver; with none free, and without a frame, by the pin's interrupt.
 * @param[in]     pin   GPIO number
 * @param[in]     type  Which edges
 * @param[in,out] edges Where to; NULL: no more, and its memory is not touched again
 * @return The GPIO error
 */
MUST_USE err_h esp_gpio_edges(uint8_t pin, gpio_int_type_t type, sys_io_edges_t* edges);

/* ----------------------------------------------------------------------------
 * PWM (esp_gpio_pwm.c)
 *
 * PWM on the pins through LEDC (low-speed mode, APB clock). LEDC is shared only with other LEDC users (MCPWM, RMT,
 * GPTimer have their own timers); the Kconfig masks keep timers and channels for them. Two pools, shared by every PWM
 * pin:
 * - channels in CONFIG_ESP_GPIO_PWM_CHANNEL_MASK: one per PWM pin, reserved by esp_gpio_pwm_claim();
 * - timers in CONFIG_ESP_GPIO_PWM_TIMER_MASK: one per frequency. Pins at one frequency share a timer, so there are
 *   as many frequencies at once as timers. A pin binds a timer at its first frequency or duty write (a duty without a
 *   frequency first runs at CONFIG_ESP_GPIO_PWM_DEFAULT_FREQ_HZ).
 * A new frequency joins the timer already running it, else retunes the pin's own timer when no other pin uses it, else
 * takes a free timer; with none free it is ERR_IO_PWM_TIMERS_EXHAUSTED and the pin keeps its frequency. Every function
 * expects the lock of the pins held.
 * ------------------------------------------------------------------------- */

/** @brief The source clock of every LEDC timer (LEDC_USE_APB_CLK), in Hz. */
#define ESP_GPIO_PWM_SRC_CLK_HZ 80000000u

/**
 * @brief The lowest PWM frequency, in Hz. At 14-bit resolution the divider (at most 1023.99) reaches ~4.8 Hz.
 */
#define ESP_GPIO_PWM_FREQ_MIN_HZ 5u

/**
 * @brief The highest PWM frequency, in Hz. The resolution is log2(80 MHz / frequency), kept at 4 bits (16 duty steps)
 * or more.
 */
#define ESP_GPIO_PWM_FREQ_MAX_HZ (ESP_GPIO_PWM_SRC_CLK_HZ >> 4)

/** @brief The timer value of a pin that is not bound to a timer. */
#define ESP_GPIO_PWM_TIMER_NONE 0xFFu

/**
 * @brief Reserves a channel for a pin going into PWM mode. Its output stays off (no timer) until the first frequency
 * or duty write.
 * @param[in,out] pin The pin
 * @return ERR_IO_PWM_CHANNELS_EXHAUSTED when every channel is in use
 */
MUST_USE err_h esp_gpio_pwm_claim(esp_gpio_pin_t* pin);

/**
 * @brief Runs the pin at frequency_Hz (ESP_GPIO_PWM_FREQ_MIN_HZ..ESP_GPIO_PWM_FREQ_MAX_HZ, checked by the
 * caller), keeping its duty.
 * @param[in,out] pin          The pin
 * @param[in]     frequency_Hz PWM frequency in Hz
 * @return ERR_IO_PWM_TIMERS_EXHAUSTED when the frequency needs a timer and none is free
 */
MUST_USE err_h esp_gpio_pwm_set_frequency(esp_gpio_pin_t* pin, uint32_t frequency_Hz);

/**
 * @brief Sets the pin's duty (0..IO_PWM_DUTY_MAX, checked by the caller); binds a timer at the default frequency if
 * the pin has none yet.
 * @param[in,out] pin  The pin
 * @param[in]     duty 0..IO_PWM_DUTY_MAX
 * @return ERR_IO_PWM_TIMERS_EXHAUSTED when that needs a timer and none is free
 */
MUST_USE err_h esp_gpio_pwm_set_duty(esp_gpio_pin_t* pin, uint16_t duty);

/**
 * @brief Stops the output (low), frees the channel and drops the pin from its timer (the last pin frees the timer).
 * Every step runs.
 * @param[in,out] pin The pin
 * @return The first failure of the steps
 */
MUST_USE err_h esp_gpio_pwm_release(esp_gpio_pin_t* pin);

/* ----------------------------------------------------------------------------
 * ADC (esp_gpio_adc.c)
 *
 * The pins in ADC mode: one continuous conversion over their ADC1 channels. Every 10 ms a task gives each pin the average
 * of the samples of that time (esp_gpio_adc_t.last_mV) and publishes the events of its armed thresholds, deferred.
 * ------------------------------------------------------------------------- */

/**
 * @brief Starts the task of the ADC readings and of the debounced switches, once per boot.
 * @return The error of the task start
 */
MUST_USE err_h esp_gpio_adc_start(void);

/**
 * @brief Rebuilds the conversion for the pins in ADC mode now: after a pin enters or leaves ADC mode. The lock of the
 * pins not held (it takes it).
 * @return The error of the ADC driver
 */
MUST_USE err_h esp_gpio_adc_update_channels(void);
