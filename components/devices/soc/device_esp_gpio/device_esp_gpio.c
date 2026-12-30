/**
 * @file device_esp_gpio.c
 * @brief The chip's own pins as one device, type 0x0040, on the IO contract: digital inputs and outputs, PWM
 * (LEDC, esp_gpio_pwm.c), ADC (ADC1 and its task, esp_gpio_adc.c), edge and threshold events.
 *
 * Portable across ESP32 and ESP32-S3 via ESP-IDF SOC_* capabilities and calibration scheme guards. A pin's index is its
 * GPIO. One device per board: a second CREATE is refused. Nothing includes it: the rest of the firmware reaches it by its
 * ID and the IO contract's ops; esp_gpio.h is private to this folder.
 */
#include <string.h>

#include "board_time.h"
#include "driver/gpio.h"
#include "errors_esp.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_continuous.h"
#include "esp_gpio.h"
#include "esp_private/esp_gpio_reserve.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#if defined(CONFIG_SPIRAM_MODE_OCT) && CONFIG_SPIRAM_MODE_OCT
#include "esp_private/spi_flash_os.h"
#endif
#if defined(CONFIG_USJ_ENABLE_USB_SERIAL_JTAG) && CONFIG_USJ_ENABLE_USB_SERIAL_JTAG
#include "soc/usb_pins.h"
#endif
#include "kconfig/device_esp_gpio.h"
#include "sys_device_driver.h"
#include "sys_event.h"
#include "sys_io_driver.h"
#include "utils.h"

SYS_DEVICE_TYPE_DECLARE(ESP_GPIO, 0x0040)

/** @brief CREATE's struct (wire format): none, the device takes no configuration. */
typedef cmd_none_t esp_gpio_cfg_t;

/** @brief The debounce window of a switch's edges, in microseconds (Kconfig, in ms). */
#define DEBOUNCE_US ((uint64_t)CONFIG_ESP_GPIO_DEBOUNCE_MS * 1000u)

/** @brief The device instance: its ID, its pins and its registry resource (the SYS_DEVICE_CTX). */
typedef struct {
  uint8_t id;
  sys_io_pins_t pins;    // which pins exist, which are locked and by whom
  sys_device_res_t res;  // the pins and the instance, given back by the registry
} gpio_t;

#define SYS_DEVICE_CTX gpio_t

/**
 * @brief The pins' real state, shared with the ISR and the ADC task, so it is not in the device's struct. Only the
 * device's ops, serialized by the registry, configure a pin or release it, and they write with gpio_mutex (the lock of the
 * pins) held. So an op reads which pins are configured, and their modes, without it; the rest of a pin's state is under it.
 */
static struct {
  esp_gpio_pin_t pin[GPIO_NUM_MAX];
  uint64_t configured;  // bit per pin: its slot is live
  gpio_t* dev;          // the instance, NULL while there is none
  uint8_t device_id;    // its ID: the source of the pin events
} s_gpio = {.device_id = SYS_DEVICE_ID_NONE};

/** @brief Guards s_gpio between the device's ops and the ADC task. An op that uses only a pin's mode does not take it. */
U_MUTEX_DEFINE(gpio_mutex);

esp_gpio_pin_t* esp_gpio_pin(uint8_t pin) {
  return pin < GPIO_NUM_MAX && (s_gpio.configured & (1ULL << pin)) ? &s_gpio.pin[pin] : NULL;
}

void esp_gpio_lock(void) {
  (void)xSemaphoreTake(gpio_mutex, portMAX_DELAY);
}

bool esp_gpio_try_lock(TickType_t ticks) {
  return xSemaphoreTake(gpio_mutex, ticks) == pdTRUE;
}

void esp_gpio_unlock(void) {
  (void)xSemaphoreGive(gpio_mutex);
}

uint8_t esp_gpio_device_id(void) {
  return s_gpio.device_id;
}

/**
 * @brief Maps a pin mode to the fields of ESP-IDF's gpio_config_t. A GPIO_MODE_DISABLE (0) entry marks a mode the table
 * does not handle (PWM and ADC), so a mode is checked by one lookup.
 */
static const struct {
  gpio_mode_t mode;
  gpio_pullup_t pull_up;
  gpio_pulldown_t pull_down;
} k_gpio_mode_map[] = {
    [SYS_IO_MODE_INPUT]                    = {GPIO_MODE_INPUT,           GPIO_PULLUP_DISABLE, GPIO_PULLDOWN_DISABLE},
    [SYS_IO_MODE_INPUT_PULLUP]             = {GPIO_MODE_INPUT,           GPIO_PULLUP_ENABLE,  GPIO_PULLDOWN_DISABLE},
    [SYS_IO_MODE_INPUT_PULLDOWN]           = {GPIO_MODE_INPUT,           GPIO_PULLUP_DISABLE, GPIO_PULLDOWN_ENABLE},
    [SYS_IO_MODE_OUTPUT_PUSH_PULL]         = {GPIO_MODE_INPUT_OUTPUT,    GPIO_PULLUP_DISABLE, GPIO_PULLDOWN_DISABLE},
    [SYS_IO_MODE_OUTPUT_OPEN_DRAIN]        = {GPIO_MODE_INPUT_OUTPUT_OD, GPIO_PULLUP_DISABLE, GPIO_PULLDOWN_DISABLE},
    [SYS_IO_MODE_OUTPUT_OPEN_DRAIN_PULLUP] = {GPIO_MODE_INPUT_OUTPUT_OD, GPIO_PULLUP_ENABLE,  GPIO_PULLDOWN_DISABLE},
};

/**
 * @brief Maps an interrupt mode to ESP-IDF's interrupt type of a digital pin. A GPIO_INTR_DISABLE (0) entry marks a mode
 * a digital pin cannot do (the ADC window modes).
 */
static const gpio_int_type_t k_gpio_intr_map[] = {
    [SYS_IO_INTR_MODE_RISING_EDGE]  = GPIO_INTR_POSEDGE,
    [SYS_IO_INTR_MODE_FALLING_EDGE] = GPIO_INTR_NEGEDGE,
    [SYS_IO_INTR_MODE_BOTH_EDGES]   = GPIO_INTR_ANYEDGE,
};

/**
 * @brief Whether a mode is digital: an input or an output driven through the GPIO matrix, whose edges the ISR sees.
 * @param mode The pin mode.
 * @return true for a digital mode.
 */
static bool is_digital(sys_io_mode_e mode) {
  return mode <= SYS_IO_MODE_OUTPUT_OPEN_DRAIN_PULLUP;
}

/**
 * @brief Whether a mode is a digital output (push-pull or open-drain).
 * @param mode The pin mode.
 * @return true for a digital output mode.
 */
static bool is_digital_output(sys_io_mode_e mode) {
  return mode == SYS_IO_MODE_OUTPUT_PUSH_PULL || mode == SYS_IO_MODE_OUTPUT_OPEN_DRAIN ||
         mode == SYS_IO_MODE_OUTPUT_OPEN_DRAIN_PULLUP;
}

/**
 * @brief Whether a mode is PWM.
 * @param mode The pin mode.
 * @return true for SYS_IO_MODE_PWM.
 */
static bool is_pwm(sys_io_mode_e mode) {
  return mode == SYS_IO_MODE_PWM;
}

/**
 * @brief Whether a mode is ADC.
 * @param mode The pin mode.
 * @return true for SYS_IO_MODE_ADC.
 */
static bool is_adc(sys_io_mode_e mode) {
  return mode == SYS_IO_MODE_ADC;
}

/**
 * @brief Gets the state of a configured pin. Called in an op of the device; to use more of the state than the mode, with
 * the lock of the pins held.
 * @param c The device.
 * @param pin The GPIO number.
 * @param[out] p The pin's state.
 * @return NULL, or ERR_IO_PIN_UNCONFIGURED.
 */
static err_h pin_configured(const gpio_t* c, uint8_t pin, esp_gpio_pin_t** p) {
  *p = esp_gpio_pin(pin);
  ERR_CHECK(*p != NULL, ERR_IO_PIN_UNCONFIGURED, .id = c->id, .pin = pin);
  return NULL;
}

/**
 * @brief Gets the state of a configured pin whose mode passes `mode_ok`. The lock of the pins: as pin_configured.
 * @param c The device.
 * @param pin The GPIO number.
 * @param mode_ok The mode check, e.g. is_pwm.
 * @param[out] p The pin's state.
 * @return NULL, ERR_IO_PIN_UNCONFIGURED, or ERR_IO_WRONG_MODE.
 */
static err_h pin_in_mode(const gpio_t* c, uint8_t pin, bool (*mode_ok)(sys_io_mode_e), esp_gpio_pin_t** p) {
  ERR_TRY(pin_configured(c, pin, p));
  ERR_CHECK(mode_ok((*p)->pin_mode), ERR_IO_WRONG_MODE, .id = c->id, .pin = pin, .mode = (*p)->pin_mode);
  return NULL;
}

/* ---- A pin's setup and release ---- */

/**
 * @brief Sets up an ADC1 pin: its channel, and its calibration at 12 dB with the chip's scheme (curve fitting on S3, line
 * fitting on ESP32).
 * @param c The device.
 * @param[in,out] p The pin; its channel and calibration handle are set here.
 * @return NULL, ERR_IO_FEATURE_UNSUPPORTED when the pin is not on ADC1, or the calibration error.
 */
static err_h configure_adc(const gpio_t* c, esp_gpio_pin_t* p) {
  adc_unit_t unit = 0;
  ERR_CHECK(adc_continuous_io_to_channel(p->io_num, &unit, &p->hw.adc.channel) == ESP_OK && unit == ADC_UNIT_1,
            ERR_IO_FEATURE_UNSUPPORTED, .id = c->id, .pin = p->io_num);
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
  const adc_cali_curve_fitting_config_t cali = {
      .unit_id = ADC_UNIT_1,
      .chan = p->hw.adc.channel,
      .atten = ADC_ATTEN_DB_12,
      .bitwidth = SOC_ADC_DIGI_MAX_BITWIDTH,
  };
  return ERR_ESP(adc_cali_create_scheme_curve_fitting(&cali, &p->hw.adc.cali_handle));
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
  const adc_cali_line_fitting_config_t cali = {
      .unit_id = ADC_UNIT_1,
      .atten = ADC_ATTEN_DB_12,
      .bitwidth = SOC_ADC_DIGI_MAX_BITWIDTH,
#if CONFIG_IDF_TARGET_ESP32
      .default_vref = 1100,
#endif
  };
  return ERR_ESP(adc_cali_create_scheme_line_fitting(&cali, &p->hw.adc.cali_handle));
#else
#error "Unsupported target: no ADC calibration scheme available"
#endif
}

/**
 * @brief Deletes an ADC calibration handle made by configure_adc.
 * @param cali The handle, or NULL (nothing to do).
 * @return NULL, or the calibration error.
 */
static err_h delete_adc_cali(adc_cali_handle_t cali) {
  if (cali == NULL) {
    return NULL;
  }
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
  return ERR_ESP(adc_cali_delete_scheme_curve_fitting(cali));
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
  return ERR_ESP(adc_cali_delete_scheme_line_fitting(cali));
#else
  return NULL;
#endif
}

/**
 * @brief Sets up a PWM pin: its LEDC channel is reserved, and the pin is held low until the first frequency or duty
 * write binds a timer. It does not use gpio_config(): that reserves the pin as an output, and LEDC then warns that the
 * pin is taken.
 * @param c The device.
 * @param[in,out] p The pin; its channel is set here.
 * @return NULL, ERR_IO_MODE_UNSUPPORTED when the pin cannot be an output, or the PWM or GPIO error.
 */
static err_h configure_pwm(const gpio_t* c, esp_gpio_pin_t* p) {
  const gpio_num_t pin = (gpio_num_t)p->io_num;
  ERR_CHECK((SOC_GPIO_VALID_OUTPUT_GPIO_MASK & (1ULL << pin)) != 0, ERR_IO_MODE_UNSUPPORTED, .id = c->id,
            .pin = p->io_num, .mode = SYS_IO_MODE_PWM);
  ERR_TRY(esp_gpio_pwm_claim(p));
  err_h err = ERR_ESP(gpio_set_level(pin, 0));
  if (err == NULL) {
    err = ERR_ESP(gpio_set_pull_mode(pin, GPIO_FLOATING));
  }
  if (err == NULL) {
    err = ERR_ESP(gpio_set_direction(pin, GPIO_MODE_OUTPUT));
  }
  if (err != NULL) {
    ERR_KEEP_FIRST(err, esp_gpio_pwm_release(p));  // only frees the channel: no timer is bound yet
  }
  return err;
}

/**
 * @brief Sets up a digital pin (input or output, with its pulls) through gpio_config().
 * @param c The device.
 * @param p The pin, with its mode set.
 * @return NULL, ERR_IO_MODE_UNSUPPORTED for a mode or pin the chip cannot do, or the GPIO error.
 */
static err_h configure_digital(const gpio_t* c, const esp_gpio_pin_t* p) {
  const sys_io_mode_e mode = p->pin_mode;
  ERR_CHECK(mode < ARRAY_LEN(k_gpio_mode_map) && k_gpio_mode_map[mode].mode != GPIO_MODE_DISABLE,
            ERR_IO_MODE_UNSUPPORTED, .id = c->id, .pin = p->io_num, .mode = mode);
  const bool can_output = (SOC_GPIO_VALID_OUTPUT_GPIO_MASK & (1ULL << p->io_num)) != 0;
  ERR_CHECK(!is_digital_output((sys_io_mode_e)mode) || can_output, ERR_IO_MODE_UNSUPPORTED, .id = c->id,
            .pin = p->io_num, .mode = mode);
#if CONFIG_IDF_TARGET_ESP32
  // Classic ESP32 input-only pins (GPIO 34..39) have no internal pull-up or pull-down resistors.
  const bool wants_pull =
      k_gpio_mode_map[mode].pull_up == GPIO_PULLUP_ENABLE || k_gpio_mode_map[mode].pull_down == GPIO_PULLDOWN_ENABLE;
  ERR_CHECK(can_output || !wants_pull, ERR_IO_MODE_UNSUPPORTED, .id = c->id, .pin = p->io_num, .mode = mode);
#endif
  const gpio_config_t cfg = {
      .pin_bit_mask = (1ULL << p->io_num),
      .mode = k_gpio_mode_map[mode].mode,
      .pull_up_en = k_gpio_mode_map[mode].pull_up,
      .pull_down_en = k_gpio_mode_map[mode].pull_down,
      .intr_type = GPIO_INTR_DISABLE,
  };
  return ERR_ESP(gpio_config(&cfg));
}

/**
 * @brief Puts an unconfigured pin into `mode`. Needs the lock of the pins held. Its slot goes live only when that worked.
 * A pin a native peripheral holds (reserved in ESP-IDF since CREATE: flash, PSRAM, a bus started later) is no device's:
 * ERR_DEV_PIN_LOCKED with owner SYS_DEVICE_ID_NONE.
 * @param c The device.
 * @param pin The GPIO number.
 * @param mode The pin mode (sys_io_mode_e).
 * @return NULL, or ERR_IO_PIN_IN_USE, ERR_DEV_PIN_LOCKED, or the setup error of the mode.
 */
static err_h configure_pin(const gpio_t* c, uint8_t pin, sys_io_mode_e mode) {
  const esp_gpio_pin_t* existing = esp_gpio_pin(pin);
  ERR_CHECK(existing == NULL, ERR_IO_PIN_IN_USE, .id = c->id, .pin = pin, .mode = existing->pin_mode);
  ERR_CHECK(!esp_gpio_is_reserved(BIT64(pin)), ERR_DEV_PIN_LOCKED, .id = c->id, .pin = pin,
            .owner = SYS_DEVICE_ID_NONE);
  esp_gpio_pin_t* p = &s_gpio.pin[pin];
  *p = (esp_gpio_pin_t){.io_num = pin, .pin_mode = (sys_io_mode_e)mode};
  ERR_TRY(mode == SYS_IO_MODE_ADC   ? configure_adc(c, p)
          : mode == SYS_IO_MODE_PWM ? configure_pwm(c, p)
                                    : configure_digital(c, p));
  s_gpio.configured |= 1ULL << pin;
  return NULL;
}

/**
 * @brief Puts a pin back to unconfigured: stops its PWM, removes its interrupt, resets it and frees its ADC calibration.
 * Every step runs.
 * @param pin The GPIO number.
 * @return The first failure of the steps, or NULL.
 */
static err_h release_pin(uint8_t pin) {
  bool was_adc = false;
  adc_cali_handle_t cali = NULL;
  err_h err = NULL;
  {
    U_MUTEX_GUARD(gpio_mutex);
    esp_gpio_pin_t* p = esp_gpio_pin(pin);
    if (p == NULL) {
      return NULL;
    }
    was_adc = p->pin_mode == SYS_IO_MODE_ADC;
    cali = was_adc ? p->hw.adc.cali_handle : NULL;
    // Under the lock: the PWM pools are shared by every PWM pin, and the ISR reads the slot until it is cleared.
    if (p->pin_mode == SYS_IO_MODE_PWM) {
      ERR_KEEP_FIRST(err, esp_gpio_pwm_release(p));
    }
    if (p->edges) {
      ERR_KEEP_FIRST(err, esp_gpio_edges(pin, GPIO_INTR_DISABLE, NULL));
    }
    if (is_digital(p->pin_mode) && p->intr.mode != SYS_IO_INTR_DISABLE) {
      ERR_KEEP_FIRST(err, ERR_ESP(gpio_isr_handler_remove((gpio_num_t)pin)));
    }
    s_gpio.configured &= ~(1ULL << pin);
    memset(p, 0, sizeof(*p));
  }

  ERR_KEEP_FIRST(err, ERR_ESP(gpio_reset_pin((gpio_num_t)pin)));
  if (was_adc) {
    ERR_KEEP_FIRST(err, delete_adc_cali(cali));
    ERR_KEEP_FIRST(err, esp_gpio_adc_update_channels());
  }
  return err;
}

/**
 * @brief Releases every configured pin: the unlocked ones, or all of them when `all`. Every pin is tried.
 * @param c The device.
 * @param all true to release the locked pins too.
 * @return The first failure, or NULL.
 */
static err_h release_pins(const gpio_t* c, bool all) {
  esp_gpio_lock();
  const uint64_t mask = s_gpio.configured & (all ? ~0ULL : ~c->pins.locked);
  esp_gpio_unlock();
  err_h err = NULL;
  for (uint8_t pin = 0; pin < GPIO_NUM_MAX; pin++) {
    if (mask & (1ULL << pin)) {
      ERR_KEEP_FIRST(err, release_pin(pin));
    }
  }
  return err;
}

/* ---- IO contract ---- */

/**
 * @brief CONTRACT_IO OP_MODE (write): configures a free or caller-locked pin's mode, and updates the ADC channels when
 * the pin enters ADC mode.
 * @param c The device.
 * @param args The pin and its mode.
 * @return NULL, or the error (the pin is not free, or the configuration failed).
 */
OP_DECLARE_WRITE(CONTRACT_IO, OP_MODE) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  esp_gpio_lock();
  err_h err = configure_pin(c, args->pin, args->mode);
  esp_gpio_unlock();
  if (err == NULL && args->mode == SYS_IO_MODE_ADC) {
    err = esp_gpio_adc_update_channels();  // without the lock: it takes it itself
    if (err != NULL) {
      ERR_KEEP_FIRST(err, release_pin(args->pin));  // free for the next try; the conversion of the others starts again
    }
  }
  return err;
}

/**
 * @brief CONTRACT_IO OP_RESET (write): releases a single pin back to unconfigured.
 * @param c The device.
 * @param args The pin.
 * @return NULL, or the error of the pin check or the release.
 */
OP_DECLARE_WRITE(CONTRACT_IO, OP_RESET) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  return release_pin(args->pin);
}

/** @brief The `level` argument of drive() that inverts the pin's current level. */
#define LEVEL_TOGGLE (-1)

/**
 * @brief Drives a push-pull or open-drain pin to a level. The caller has checked who may write it.
 * @param c The device.
 * @param pin The GPIO number.
 * @param level 0, 1, or LEVEL_TOGGLE.
 * @return NULL, or the pin's state error or the GPIO error.
 */
static err_h drive(const gpio_t* c, uint8_t pin, int level) {
  esp_gpio_pin_t* p;
  ERR_TRY(pin_in_mode(c, pin, is_digital_output, &p));
  const int to = level == LEVEL_TOGGLE ? gpio_get_level((gpio_num_t)pin) == 0 : level;
  return ERR_ESP(gpio_set_level((gpio_num_t)pin, (uint32_t)to));
}

/**
 * @brief CONTRACT_IO OP_LEVEL (write): drives a digital output pin high or low.
 * @param c The device.
 * @param args The pin and its level (0 or 1).
 * @return NULL, or ERR_BAD_ARG, the pin check error, or the drive error.
 */
OP_DECLARE_WRITE(CONTRACT_IO, OP_LEVEL) {
  ERR_CHECK(args->level <= 1, ERR_BAD_ARG);
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  return drive(c, args->pin, args->level);
}

/**
 * @brief CONTRACT_IO OP_LEVEL (read): samples any configured digital pin, locked pins included.
 * @param c The device.
 * @param args The pin.
 * @return NULL with the level, or the pin check error, or ERR_IO_PIN_UNCONFIGURED, or ERR_IO_WRONG_MODE.
 */
OP_DECLARE_READ(CONTRACT_IO, OP_LEVEL) {
  ERR_TRY(sys_io_pins_check(&c->pins, c->id, args->pin));
  esp_gpio_pin_t* p;
  ERR_TRY(pin_in_mode(c, args->pin, is_digital, &p));
  value->pin = args->pin;
  value->level = gpio_get_level((gpio_num_t)args->pin) != 0;
  return NULL;
}

/**
 * @brief CONTRACT_IO OP_TOGGLE (write): inverts a digital output pin's current logic level.
 * @param c The device.
 * @param args The pin.
 * @return NULL, or the pin check error or the drive error.
 */
OP_DECLARE_WRITE(CONTRACT_IO, OP_TOGGLE) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  return drive(c, args->pin, LEVEL_TOGGLE);
}

/**
 * @brief CONTRACT_IO OP_FAST_DRIVE (read, LOCAL): returns the IRAM-resident, ISR-safe low and high setters of a
 * digital output pin the caller owns or that is free.
 * @param c The device.
 * @param args The pin.
 * @return NULL with the setters and their context, or an error (the pin check, or the pin is not a digital output).
 */
OP_DECLARE_READ(CONTRACT_IO, OP_FAST_DRIVE) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  esp_gpio_pin_t* p;
  ERR_TRY(pin_in_mode(c, args->pin, is_digital_output, &p));
  value->set_low = esp_gpio_fast_low;
  value->set_high = esp_gpio_fast_high;
  value->ctx = (void*)(uintptr_t)args->pin;
  return NULL;
}

/**
 * @brief CONTRACT_IO OP_PULSE (read, LOCAL): one exact pulse on a digital output, and the pin's level at a set time.
 * @param c The device.
 * @param args The pin, the level and the times.
 * @return NULL with the level, or ERR_BAD_ARG, ERR_RANGE, the pin check error, or the pin is not a digital output.
 */
OP_DECLARE_READ(CONTRACT_IO, OP_PULSE) {
  ERR_CHECK(args->level <= 1, ERR_BAD_ARG);
  ERR_CHECK_RANGE(args->drive_us, 1, IO_PULSE_MAX_US);
  if (args->sample_us != 0) {
    ERR_CHECK_RANGE(args->sample_us, args->drive_us, args->drive_us + IO_SAMPLE_MAX_US);
  }
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  esp_gpio_pin_t* p;
  ERR_TRY(pin_in_mode(c, args->pin, is_digital_output, &p));
  value->pin = args->pin;
  value->level = esp_gpio_pulse(args->pin, args);
  return NULL;
}

/**
 * @brief CONTRACT_IO OP_VOLTAGE (read): returns the ADC task's latest filtered voltage reading of an ADC pin, in mV.
 * @param c The device.
 * @param args The pin.
 * @return NULL with the voltage, or the pin check error, or ERR_IO_WRONG_MODE, or ERR_IO_PIN_UNCONFIGURED.
 */
OP_DECLARE_READ(CONTRACT_IO, OP_VOLTAGE) {
  ERR_TRY(sys_io_pins_check(&c->pins, c->id, args->pin));
  esp_gpio_pin_t* p;
  U_MUTEX_GUARD(gpio_mutex);
  ERR_TRY(pin_in_mode(c, args->pin, is_adc, &p));
  value->pin = args->pin;
  value->voltage_mV = p->hw.adc.last_mV;
  return NULL;
}

/* ---- Pin interrupts ---- */

/**
 * @brief The edge interrupt of an armed digital pin: publishes its edge (rising or falling), debounced for a switch.
 * The ISR service is installed without ESP_INTR_FLAG_IRAM, so this runs with the cache on and may call flash code. A
 * publish from an ISR is always deferred to the event task, and a drop there is counted and reported by it: the publish
 * returns NULL.
 * @param arg The pin's esp_gpio_pin_t.
 */
static void pin_isr(void* arg) {
  esp_gpio_pin_t* pin = arg;
  const sys_io_intr_mode_e mode = pin->intr.mode;
  if (mode == SYS_IO_INTR_DISABLE) {
    return;
  }
  // Only switches are debounced. A chip's alert line (debounce off) holds a latched flag: an edge dropped here would
  // never be followed by another, so the flag would stay set and the line stuck asserted.
  if (pin->intr.debounce) {
    const uint64_t now_us = board_time_uptime_us();
    if (now_us - pin->last_isr_us < DEBOUNCE_US) {
      pin->unsettled = true;  // it may be the last one: esp_gpio_settle_edges() looks at the level after the window
      return;
    }
    pin->last_isr_us = now_us;
  }
  // A one-edge mode publishes its own edge (the level may have bounced back already); both edges: the level now.
  const bool rising = mode == SYS_IO_INTR_MODE_RISING_EDGE ||
                      (mode == SYS_IO_INTR_MODE_BOTH_EDGES && gpio_get_level((gpio_num_t)pin->io_num) != 0);
  pin->told_level = rising;
  err_h err = rising ? SYS_EVENT_PUBLISH(IO_EV_RISING, s_gpio.device_id, pin->io_num, .level = 1)
                     : SYS_EVENT_PUBLISH(IO_EV_FALLING, s_gpio.device_id, pin->io_num, .level = 0);
  (void)err;
}

void esp_gpio_settle_edges(void) {
  uint64_t rose = 0, fell = 0;
  if (!esp_gpio_try_lock(MSEC(5))) {
    return;  // the next turn
  }
  const uint8_t source = s_gpio.device_id;
  for (uint8_t i = 0; i < GPIO_NUM_MAX; i++) {
    esp_gpio_pin_t* p = esp_gpio_pin(i);
    if (p == NULL || !p->unsettled || board_time_uptime_us() - p->last_isr_us < DEBOUNCE_US) {
      continue;
    }
    p->unsettled = false;  // before the level: an edge from now on publishes, or says so again
    const uint8_t level = gpio_get_level((gpio_num_t)i) != 0;
    if (p->intr.mode == SYS_IO_INTR_MODE_BOTH_EDGES && level != p->told_level) {
      p->told_level = level;
      *(level ? &rose : &fell) |= 1ULL << i;
    }
  }
  esp_gpio_unlock();
  // Nobody to return to: a failed publish (the queue full) is reported.
  for (uint8_t i = 0; i < GPIO_NUM_MAX; i++) {
    if (rose & (1ULL << i)) {
      err_report(SYS_EVENT_PUBLISH_DEFER(IO_EV_RISING, source, i, .level = 1));
    } else if (fell & (1ULL << i)) {
      err_report(SYS_EVENT_PUBLISH_DEFER(IO_EV_FALLING, source, i, .level = 0));
    }
  }
}

/**
 * @brief Arms or disarms the edge interrupt of a digital pin. Needs the lock of the pins held. A failed arm leaves the
 * pin disarmed.
 * @param c The device.
 * @param[in,out] p The pin.
 * @param cfg The interrupt config: the mode (an edge, or SYS_IO_INTR_DISABLE) and the debounce flag.
 * @return NULL, ERR_IO_FEATURE_UNSUPPORTED for a mode a digital pin cannot do, or the GPIO error.
 */
static err_h arm_digital(const gpio_t* c, esp_gpio_pin_t* p, const sys_io_intr_cfg_t* cfg) {
  const gpio_num_t pin = (gpio_num_t)p->io_num;
  if (p->edges) {
    ERR_TRY(esp_gpio_edges(p->io_num, GPIO_INTR_DISABLE, NULL));
    p->edges = false;
  }
  if (cfg->mode == SYS_IO_INTR_DISABLE) {
    p->intr = *cfg;
    err_h err = ERR_ESP(gpio_isr_handler_remove(pin));
    ERR_KEEP_FIRST(err, ERR_ESP(gpio_set_intr_type(pin, GPIO_INTR_DISABLE)));
    return err;
  }
  ERR_CHECK(cfg->mode < ARRAY_LEN(k_gpio_intr_map) && k_gpio_intr_map[cfg->mode] != GPIO_INTR_DISABLE,
            ERR_IO_FEATURE_UNSUPPORTED, .id = c->id, .pin = p->io_num);
  p->intr = *cfg;
  p->last_isr_us = 0;
  p->unsettled = false;
  p->told_level = gpio_get_level(pin) != 0;
  err_h err = ERR_ESP(gpio_set_intr_type(pin, k_gpio_intr_map[cfg->mode]));
  if (err == NULL) {
    err = ERR_ESP(gpio_isr_handler_add(pin, pin_isr, p));  // enables the interrupt; replaces an earlier handler
  }
  if (err != NULL) {
    p->intr.mode = SYS_IO_INTR_DISABLE;
    (void)gpio_isr_handler_remove(pin);  // only clears the slot; the cause above is what gets reported
  }
  return err;
}

/**
 * @brief Arms or disarms the threshold and window events of an ADC pin. Needs the lock of the pins held. The ADC task
 * checks them on every reading.
 * @param c The device.
 * @param[in,out] p The ADC pin.
 * @param cfg The interrupt config: the mode, and the thresholds, hysteresis and event counter of the ADC.
 * @return NULL, ERR_IO_FEATURE_UNSUPPORTED for both edges, or the range error of the window.
 */
static err_h arm_adc(const gpio_t* c, esp_gpio_pin_t* p, const sys_io_intr_cfg_t* cfg) {
  ERR_CHECK(cfg->mode != SYS_IO_INTR_MODE_BOTH_EDGES, ERR_IO_FEATURE_UNSUPPORTED, .id = c->id, .pin = p->io_num);
  if (cfg->mode == SYS_IO_INTR_ADC_WINDOW_OUTSIDE || cfg->mode == SYS_IO_INTR_ADC_WINDOW_INSIDE) {
    ERR_CHECK_RANGE(cfg->adc.threshold_down_mV, 0, cfg->adc.threshold_up_mV);
  }
  p->intr = *cfg;
  p->hw.adc.alert_active = false;
  p->hw.adc.past_count = 0;
  return NULL;
}

/**
 * @brief CONTRACT_IO OP_INTR (write): arms digital edge (ISR) or ADC threshold and window events on a pin (`IO_EVENTS`,
 * channel = pin). Re-arming replaces the previous configuration.
 * @param c The device.
 * @param args The pin and its interrupt config.
 * @return NULL, ERR_BAD_ARG for an unknown mode or debounce flag, the pin check error, or the arm error.
 */
OP_DECLARE_WRITE(CONTRACT_IO, OP_INTR) {
  ERR_CHECK(args->cfg.mode <= SYS_IO_INTR_ADC_WINDOW_INSIDE && args->cfg.debounce <= 1, ERR_BAD_ARG);
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  esp_gpio_pin_t* p;
  U_MUTEX_GUARD(gpio_mutex);
  ERR_TRY(pin_configured(c, args->pin, &p));
  if (p->pin_mode == SYS_IO_MODE_ADC) {
    return arm_adc(c, p, &args->cfg);
  }
  ERR_CHECK(is_digital(p->pin_mode), ERR_IO_WRONG_MODE, .id = c->id, .pin = args->pin, .mode = p->pin_mode);
  return arm_digital(c, p, &args->cfg);
}

/**
 * @brief CONTRACT_IO OP_EDGES (write, LOCAL): the edges of a digital pin are noted in the caller's memory, or no more. It takes the
 * pin's interrupt: its events (INTR) end.
 * @param c The device.
 * @param args The pin, and where to (NULL: no more).
 * @return NULL, ERR_BAD_ARG (also a `frame_us` over 32767), ERR_IO_FEATURE_UNSUPPORTED for a mode that is no edge, the pin check error, or the GPIO error.
 */
OP_DECLARE_WRITE(CONTRACT_IO, OP_EDGES) {
  sys_io_edges_t* edges = args->edges;
  gpio_int_type_t type = GPIO_INTR_DISABLE;
  if (edges != NULL) {
    ERR_CHECK(edges->us != NULL && edges->frame_us <= INT16_MAX, ERR_BAD_ARG);
    type = edges->mode < ARRAY_LEN(k_gpio_intr_map) ? k_gpio_intr_map[edges->mode] : GPIO_INTR_DISABLE;
    ERR_CHECK(type != GPIO_INTR_DISABLE, ERR_IO_FEATURE_UNSUPPORTED, .id = c->id, .pin = args->pin);
  }
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  esp_gpio_pin_t* p;
  U_MUTEX_GUARD(gpio_mutex);
  ERR_TRY(pin_in_mode(c, args->pin, is_digital, &p));
  p->intr.mode = SYS_IO_INTR_DISABLE;
  p->edges = false;
  ERR_TRY(esp_gpio_edges(args->pin, type, edges));
  p->edges = edges != NULL;
  return NULL;
}

/**
 * @brief CONTRACT_IO OP_PWM_FREQ (write): sets the LEDC timer frequency of a PWM pin.
 * @param c The device.
 * @param args The pin and the frequency, in Hz (ESP_GPIO_PWM_FREQ_MIN_HZ..ESP_GPIO_PWM_FREQ_MAX_HZ).
 * @return NULL, or the pin check, range or PWM error.
 */
OP_DECLARE_WRITE(CONTRACT_IO, OP_PWM_FREQ) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  ERR_CHECK_RANGE(args->frequency_Hz, ESP_GPIO_PWM_FREQ_MIN_HZ, ESP_GPIO_PWM_FREQ_MAX_HZ);
  esp_gpio_pin_t* p;
  U_MUTEX_GUARD(gpio_mutex);
  ERR_TRY(pin_in_mode(c, args->pin, is_pwm, &p));
  return esp_gpio_pwm_set_frequency(p, args->frequency_Hz);
}

/**
 * @brief CONTRACT_IO OP_PWM_DUTY (write): sets the LEDC PWM duty cycle of a PWM pin.
 * @param c The device.
 * @param args The pin and the duty, 0..IO_PWM_DUTY_MAX.
 * @return NULL, or the pin check, range or PWM error.
 */
OP_DECLARE_WRITE(CONTRACT_IO, OP_PWM_DUTY) {
  ERR_TRY(sys_io_pins_check_free(&c->pins, c->id, args->pin));
  ERR_CHECK_RANGE(args->duty, 0, IO_PWM_DUTY_MAX);
  esp_gpio_pin_t* p;
  U_MUTEX_GUARD(gpio_mutex);
  ERR_TRY(pin_in_mode(c, args->pin, is_pwm, &p));
  return esp_gpio_pwm_set_duty(p, (uint16_t)args->duty);
}

/*******************************************************************************
 * CONTRACT_IO : OP_AVAILABLE / OP_LOCKED / OP_LOCK / OP_UNLOCK
 * Shared pin availability and ownership handlers; owners drive locked pins via
 * the IO ops above.
 ******************************************************************************/
SYS_IO_PINS_HANDLERS

/*******************************************************************************
 * CONTRACT_IO : OP_LEVELS / OP_VOLTAGES (read)
 * The one-pin reads above, for every pin asked.
 ******************************************************************************/
SYS_IO_LEVELS_HANDLER
SYS_IO_VOLTAGES_HANDLER

/* ---- Lifecycle ---- */

/**
 * @brief CONTRACT_SYS_DEVICE OP_RESET (write): releases the user-configured pins, preserving the pins locked by other
 * devices.
 * @param c The device.
 * @return NULL, or the first release error.
 */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  return release_pins(c, false);
}

/**
 * @brief Suspend hook: puts every PWM pin (duty 0) and the unlocked digital outputs (push-pull low, open-drain released)
 * into a safe state, saving their values for resume. A PWM goes off also when another device holds its pin: this chip
 * generates it, and once it is suspended the owner's writes are refused. A locked digital output stays with its owner.
 * @param c The device.
 * @return NULL, or the first error.
 */
static err_h suspend(gpio_t* c) {
  err_h err = NULL;
  U_MUTEX_GUARD(gpio_mutex);
  for (uint8_t pin = 0; pin < GPIO_NUM_MAX; pin++) {
    esp_gpio_pin_t* p = esp_gpio_pin(pin);
    if (p == NULL || p->suspended) {
      continue;
    }
    if (p->pin_mode == SYS_IO_MODE_PWM) {
      if (p->hw.pwm.duty == 0) {
        continue;  // off already (and maybe no timer bound yet)
      }
      p->hw.pwm.saved_duty = p->hw.pwm.duty;
      p->suspended = true;
      ERR_KEEP_FIRST(err, esp_gpio_pwm_set_duty(p, 0));
    } else if (is_digital_output(p->pin_mode) && (c->pins.locked & (1ULL << pin)) == 0) {
      p->saved_level = gpio_get_level((gpio_num_t)pin) != 0;
      p->suspended = true;
      // Open-drain: released (high); push-pull: low.
      ERR_KEEP_FIRST(err, ERR_ESP(gpio_set_level((gpio_num_t)pin, p->pin_mode != SYS_IO_MODE_OUTPUT_PUSH_PULL)));
    }
  }
  return err;
}

/**
 * @brief Resume hook: restores the PWM duties and output levels saved by suspend. A failing pin remains marked suspended,
 * so resume can be retried.
 * @param c The device.
 * @return NULL, or the first error.
 */
static err_h resume(gpio_t* c) {
  err_h err = NULL;
  U_MUTEX_GUARD(gpio_mutex);
  for (uint8_t pin = 0; pin < GPIO_NUM_MAX; pin++) {
    esp_gpio_pin_t* p = esp_gpio_pin(pin);
    if (p == NULL || !p->suspended) {
      continue;
    }
    err_h step = p->pin_mode == SYS_IO_MODE_PWM ? esp_gpio_pwm_set_duty(p, p->hw.pwm.saved_duty)
                                                : ERR_ESP(gpio_set_level((gpio_num_t)pin, p->saved_level));
    if (step == NULL) {
      p->suspended = false;
    }
    ERR_KEEP_FIRST(err, step);
  }
  return err;
}

/* ---- Create ---- */

/**
 * @brief The device's resource: every configured pin back to unconfigured, the locked ones too, and the instance let go.
 * The devices that locked pins are gone by then (REMOVE is refused while one uses this device). The ISR service and the
 * ADC task stay: they are set up once per boot.
 * @param arg The device (gpio_t*).
 * @return The first release error, or NULL.
 */
static err_h instance_release(void* arg) {
  gpio_t* c = arg;
  if (s_gpio.dev != c) {
    return NULL;  // create() failed before it took the instance
  }
  err_h err = release_pins(c, true);
  s_gpio.dev = NULL;
  s_gpio.device_id = SYS_DEVICE_ID_NONE;
  return err;
}

/**
 * @brief CREATE (init): registers the singleton instance resource, builds the valid SoC pin mask, locks the reserved
 * native, octal PSRAM and USB-JTAG pins, installs the ISR service and starts the ADC task.
 * @param id The device id.
 * @param c The device.
 * @param cfg The CREATE config (none).
 * @return NULL, ERR_DEV_ID_TAKEN when a device already exists, or the first setup error.
 */
static err_h create(uint8_t id, gpio_t* c, const esp_gpio_cfg_t* cfg) {
  ERR_CHECK(s_gpio.dev == NULL, ERR_DEV_ID_TAKEN, .id = s_gpio.device_id);
  c->id = id;
  ERR_TRY(sys_device_res_add(id, &c->res, instance_release, c));
  sys_io_pins_init(&c->pins, 0);
  c->pins.available = SOC_GPIO_VALID_GPIO_MASK;
#if defined(CONFIG_USJ_ENABLE_USB_SERIAL_JTAG) && CONFIG_USJ_ENABLE_USB_SERIAL_JTAG
  // The USB-Serial-JTAG holds D- / D+ without reserving them in ESP-IDF: reserved here for it.
  (void)esp_gpio_reserve(BIT64(USBPHY_DM_NUM) | BIT64(USBPHY_DP_NUM));
#endif
#if defined(CONFIG_SPIRAM_MODE_OCT) && CONFIG_SPIRAM_MODE_OCT
  // ESP-IDF reserves the upper data lines and DQS for an octal flash only: next to a quad flash the octal PSRAM holds
  // them unreserved.
  for (esp_mspi_io_t io = ESP_MSPI_IO_DQS; io <= ESP_MSPI_IO_D7; io++) {
    (void)esp_gpio_reserve(BIT64(esp_mspi_get_io(io)));
  }
#endif
  // The pins a native peripheral holds (flash, PSRAM, USB) are locked for no device (owner SYS_DEVICE_ID_NONE): no one
  // writes them. MODE checks the reservation again, for a peripheral started later.
  for (uint8_t pin = 0; pin < GPIO_NUM_MAX; pin++) {
    if ((c->pins.available & BIT64(pin)) && esp_gpio_is_reserved(BIT64(pin))) {
      c->pins.locked |= BIT64(pin);
    }
  }

  // Once per boot: REMOVE leaves the service installed (a second install answers ESP_ERR_INVALID_STATE).
  const esp_err_t rc = gpio_install_isr_service(0);
  ERR_TRY_ESP(rc == ESP_ERR_INVALID_STATE ? ESP_OK : rc);
  ERR_TRY(esp_gpio_adc_start());
  s_gpio.device_id = id;
  s_gpio.dev = c;
  return NULL;
}

/**
 * @brief The op table (k_ops): exposes the lifecycle reset, the IO contract and the shared pin handlers. No VOLTAGE
 * write, and no own ops.
 */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY(CONTRACT_IO, OP_LEVEL),       OP_ENTRY_W(CONTRACT_IO, OP_TOGGLE),  OP_ENTRY_W(CONTRACT_IO, OP_PWM_DUTY),
    OP_ENTRY_W(CONTRACT_IO, OP_PWM_FREQ),  OP_ENTRY_W(CONTRACT_IO, OP_MODE),    OP_ENTRY_W(CONTRACT_IO, OP_RESET),
    OP_ENTRY_R(CONTRACT_IO, OP_VOLTAGE),   OP_ENTRY_W(CONTRACT_IO, OP_INTR),    OP_ENTRY_R(CONTRACT_IO, OP_LEVELS),
    OP_ENTRY_R(CONTRACT_IO, OP_VOLTAGES),  OP_ENTRY_R(CONTRACT_IO, OP_FAST_DRIVE),
    OP_ENTRY_R(CONTRACT_IO, OP_PULSE),     OP_ENTRY_W(CONTRACT_IO, OP_EDGES),
    SYS_IO_PINS_ENTRIES,
};

SYS_DEVICE_TYPE_DEFINE(ESP_GPIO, esp_gpio_cfg_t, create, suspend, resume, k_ops)
