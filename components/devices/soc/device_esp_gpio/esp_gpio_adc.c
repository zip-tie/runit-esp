/**
 * @file esp_gpio_adc.c
 * @brief The ADC of the ESP's pins in ADC mode: one continuous conversion, and the task that filters it and raises
 * the armed thresholds (esp_gpio.h, "ADC"). Portable across ESP32 (TYPE1, 8 ADC1 channels) and ESP32-S3 (TYPE2,
 * 10 ADC1 channels).
 */
#include "errors_esp.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_continuous.h"
#include "esp_gpio.h"
#include "kconfig/device_esp_gpio.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#include "sys_event.h"
#include "utils.h"

#define ADC_FRAME_SIZE_BYTES 256
#define ADC_SAMPLE_RATE_HZ   20000
#define ADC_IIR_ALPHA        0.1f
#define ADC_CHANNELS         SOC_ADC_CHANNEL_NUM(0)  // ADC1: 8 on ESP32, 10 on ESP32-S3

/** @brief Guards the conversion: a rebuild (a device op) and a read (the task) never overlap. Never taken with the lock of
 * the pins held, nor the other way round. */
U_MUTEX_DEFINE(adc_mutex);
U_TASK_DEFINE(adc_processing_task, CONFIG_ESP_GPIO_ADC_TASK_STACK);

/** @brief The continuous conversion handle; NULL while no pin is in ADC mode. Under adc_mutex. */
static adc_continuous_handle_t s_handle;

/** @brief An event due from a threshold, kept until the lock of the pins is let go. */
typedef struct {
  uint32_t event;  // IO_EV_*
  uint8_t pin;
  int32_t mV;
} due_t;

/**
 * @brief The ADC1 channels used by the pins in ADC mode, one bit per channel. Takes the lock of the pins itself.
 * @return The channel mask.
 */
static uint16_t active_channels(void) {
  uint16_t mask = 0;
  esp_gpio_lock();
  for (uint8_t pin = 0; pin < GPIO_NUM_MAX; pin++) {
    const esp_gpio_pin_t* p = esp_gpio_pin(pin);
    if (p != NULL && p->pin_mode == SYS_IO_MODE_ADC) {
      mask |= (uint16_t)(1u << p->hw.adc.channel);
    }
  }
  esp_gpio_unlock();
  return mask;
}

/**
 * @brief Tears the conversion down, then starts it again over the channels in `mask`. A failure leaves it stopped.
 * Needs adc_mutex held.
 * @param mask The ADC1 channels to convert (bit per channel); 0 leaves it stopped.
 * @return NULL, or the ESP error of the teardown or the start.
 */
static err_h rebuild(uint16_t mask) {
  if (s_handle != NULL) {
    err_h err = ERR_ESP(adc_continuous_stop(s_handle));
    ERR_KEEP_FIRST(err, ERR_ESP(adc_continuous_deinit(s_handle)));
    s_handle = NULL;
    ERR_TRY(err);
  }
  if (mask == 0) {
    return NULL;
  }
  adc_digi_pattern_config_t pattern[ADC_CHANNELS];
  uint8_t count = 0;
  for (uint8_t ch = 0; ch < ADC_CHANNELS; ch++) {
    if (mask & (1u << ch)) {
      pattern[count++] = (adc_digi_pattern_config_t){
          .atten = ADC_ATTEN_DB_12, .channel = ch, .unit = ADC_UNIT_1, .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH};
    }
  }
  const adc_continuous_handle_cfg_t handle_cfg = {.max_store_buf_size = 4096, .conv_frame_size = ADC_FRAME_SIZE_BYTES};
  ERR_TRY_ESP(adc_continuous_new_handle(&handle_cfg, &s_handle));
  const adc_continuous_config_t cfg = {
      .pattern_num = count,
      .adc_pattern = pattern,
      .sample_freq_hz = ADC_SAMPLE_RATE_HZ,
      .conv_mode = ADC_CONV_SINGLE_UNIT_1,  // the driver picks TYPE1 (ESP32) or TYPE2 (ESP32-S3)
  };
  err_h err = ERR_ESP(adc_continuous_config(s_handle, &cfg));
  if (err == NULL) {
    err = ERR_ESP(adc_continuous_start(s_handle));
  }
  if (err != NULL) {
    (void)adc_continuous_deinit(s_handle);  // the cause above is what gets reported
    s_handle = NULL;
  }
  return err;
}

err_h esp_gpio_adc_update_channels(void) {
  const uint16_t mask = active_channels();
  U_MUTEX_GUARD(adc_mutex);
  return rebuild(mask);
}

/**
 * @brief Filters the new samples of one pin and turns the result into mV. Needs the lock of the pins held.
 * @param[in,out] adc The pin's ADC state.
 * @param sum The sum of the new samples of its channel in this frame.
 * @param count The number of those samples (not 0).
 */
static void filter(esp_gpio_adc_t* adc, uint32_t sum, uint16_t count) {
  const float average = (float)sum / count;
  if (!adc->primed) {
    // Seeded with the first average: from 0 the filter takes ~30 readings to settle, and a FALLING or window alert
    // armed right after MODE would fire on that climb.
    adc->raw_filtered = average;
    adc->primed = true;
  }
  adc->raw_filtered = (ADC_IIR_ALPHA * average) + ((1.0f - ADC_IIR_ALPHA) * adc->raw_filtered);
  int mV = 0;
  // No caller to report to: a failed conversion keeps the last good reading.
  if (adc_cali_raw_to_voltage(adc->cali_handle, (int)adc->raw_filtered, &mV) == ESP_OK) {
    adc->last_mV = (uint16_t)mV;
  }
}

/**
 * @brief Checks the thresholds of an armed ADC pin against its latest reading. An event fires once the condition has
 * held for event_counter_threshold readings in a row (0 counts as 1), then nothing until the reading is back past the
 * hysteresis. Needs the lock of the pins held.
 * @param p The ADC pin.
 * @param[out] due The event, when one is due; it is published after the lock is let go.
 * @return true when an event is due.
 */
static bool check_thresholds(esp_gpio_pin_t* p, due_t* due) {
  esp_gpio_adc_t* adc = &p->hw.adc;
  const sys_io_intr_cfg_t* intr = &p->intr;
  const int32_t mV = adc->last_mV;
  const int32_t up = intr->adc.threshold_up_mV;
  const int32_t down = intr->adc.threshold_down_mV;
  const int32_t hyst = intr->adc.hysteresis_mV;
  bool met = false;
  bool cleared = false;
  uint32_t event = 0;
  switch (intr->mode) {
    case SYS_IO_INTR_ADC_WINDOW_OUTSIDE:
      met = mV >= up || mV <= down;
      cleared = mV < up - hyst && mV > down + hyst;
      event = IO_EV_ADC_OUTSIDE;
      break;
    case SYS_IO_INTR_ADC_WINDOW_INSIDE:
      met = mV <= up && mV >= down;
      cleared = mV > up + hyst || mV < down - hyst;
      event = IO_EV_ADC_INSIDE;
      break;
    case SYS_IO_INTR_MODE_RISING_EDGE:
      met = mV >= up;
      cleared = mV < up - hyst;
      event = IO_EV_RISING;
      break;
    case SYS_IO_INTR_MODE_FALLING_EDGE:
      met = mV <= down;
      cleared = mV > down + hyst;
      event = IO_EV_FALLING;
      break;
    default:
      return false;  // disarmed; INTR refuses the other modes on an ADC pin
  }

  if (adc->alert_active) {
    if (cleared) {
      adc->alert_active = false;
    }
    return false;
  }
  if (!met) {
    adc->past_count = 0;
    return false;
  }
  const uint16_t needed = intr->adc.event_counter_threshold > 0 ? intr->adc.event_counter_threshold : 1;
  if (++adc->past_count < needed) {
    return false;
  }
  adc->alert_active = true;
  adc->past_count = 0;
  *due = (due_t){.event = event, .pin = p->io_num, .mV = mV};
  return true;
}

/**
 * @brief Publishes a due event deferred, to the event task: a listener run in this task that needs the lock of a device
 * would wait for an op that may be waiting for adc_mutex. The window events carry the reading; RISING and FALLING are
 * the edge itself.
 * @param source The device id, the source of the event.
 * @param d The due event.
 * @return The publish result.
 */
static err_h publish(uint8_t source, const due_t* d) {
  switch (d->event) {
    case IO_EV_ADC_OUTSIDE:
      return SYS_EVENT_PUBLISH_DEFER(IO_EV_ADC_OUTSIDE, source, d->pin, .mV = d->mV);
    case IO_EV_ADC_INSIDE:
      return SYS_EVENT_PUBLISH_DEFER(IO_EV_ADC_INSIDE, source, d->pin, .mV = d->mV);
    case IO_EV_RISING:
      return SYS_EVENT_PUBLISH_DEFER(IO_EV_RISING, source, d->pin, .level = 1);
    default:
      return SYS_EVENT_PUBLISH_DEFER(IO_EV_FALLING, source, d->pin, .level = 0);
  }
}

/**
 * @brief Processes one frame of the conversion: summed per channel, then every ADC pin filtered and its thresholds
 * checked. The frame is skipped when the lock of the pins is not taken within 5 ms. The due events are published after
 * the lock is let go.
 * @param frame The frame's bytes.
 * @param len The number of bytes in `frame`.
 */
static void process(const uint8_t* frame, uint32_t len) {
  uint32_t sums[ADC_CHANNELS] = {0};
  uint16_t counts[ADC_CHANNELS] = {0};
  for (uint32_t i = 0; i < len; i += SOC_ADC_DIGI_RESULT_BYTES) {
    const adc_digi_output_data_t* d = (const adc_digi_output_data_t*)&frame[i];
#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S2
    const uint8_t ch = d->type1.channel;
    const uint32_t sample = d->type1.data;
#else
    const uint8_t ch = d->type2.channel;
    const uint32_t sample = d->type2.data;
#endif
    if (ch < ADC_CHANNELS) {
      sums[ch] += sample;
      counts[ch]++;
    }
  }
  due_t due[ADC_CHANNELS];  // one ADC1 channel per pin, so at most one event each
  uint8_t due_count = 0;
  if (!esp_gpio_try_lock(MSEC(5))) {
    return;
  }
  const uint8_t source = esp_gpio_device_id();
  for (uint8_t pin = 0; pin < GPIO_NUM_MAX; pin++) {
    esp_gpio_pin_t* p = esp_gpio_pin(pin);
    if (p == NULL || p->pin_mode != SYS_IO_MODE_ADC || counts[p->hw.adc.channel] == 0) {
      continue;
    }
    filter(&p->hw.adc, sums[p->hw.adc.channel], counts[p->hw.adc.channel]);
    if (due_count < ADC_CHANNELS && check_thresholds(p, &due[due_count])) {
      due_count++;
    }
  }
  esp_gpio_unlock();
  // Nobody to return to: a failed publish (the queue full) is reported.
  for (uint8_t i = 0; i < due_count; i++) {
    err_report(publish(source, &due[i]));
  }
}

/**
 * @brief The ADC task: reads a frame of the conversion (waiting up to 10 ms), processes it, and sleeps 10 ms.
 * @param arg Unused.
 */
static void adc_task(void* arg) {
  (void)arg;
  uint8_t frame[ADC_FRAME_SIZE_BYTES];
  while (1) {
    uint32_t len = 0;
    esp_err_t rc = ESP_OK;
    {
      U_MUTEX_GUARD(adc_mutex);
      if (s_handle != NULL) {
        rc = adc_continuous_read(s_handle, frame, sizeof(frame), &len, MSEC(10));
      }
    }
    // INVALID_STATE: the driver's buffer overflowed (the task fell behind); the frame read is still good.
    if ((rc == ESP_OK || rc == ESP_ERR_INVALID_STATE) && len > 0) {
      process(frame, len);
    }
    vTaskDelay(MSEC(10));
  }
}

err_h esp_gpio_adc_start(void) {
  if (adc_processing_task == NULL) {
    U_TASK_TRY_START_ON_CORE(adc_processing_task, adc_task, NULL, CONFIG_ESP_GPIO_ADC_TASK_PRIO, 0);
    ERR_CHECK(adc_processing_task != NULL, ERR_NO_MEM, .size = CONFIG_ESP_GPIO_ADC_TASK_STACK);
  }
  return NULL;
}
