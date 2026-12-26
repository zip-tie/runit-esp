/**
 * @file device_esp_led_strip.c
 * @brief A strip of addressable LEDs (WS2812, WS2811, SK6812) on a pin of the ESP itself, type 0x0051.
 *
 * The strip is a picture, a colour for each LED: an op draws in it, or starts an effect that draws it anew for every step
 * of the timer (effects/led_effects.h). What is sent is the picture dimmed by the brightness, in the order of the LEDs' kind
 * (output/led_out.h). Sending takes milliseconds, so nobody waits for it: a picture made meanwhile goes out at the next step.
 */
#include <string.h>

#include "board_mem.h"
#include "board_time.h"
#include "device_esp_led_strip_ops.h"
#include "effects/led_effects.h"
#include "kconfig/device_esp_led_strip.h"
#include "output/led_out.h"
#include "sys_device_driver.h"
#include "sys_device_timer.h"
#include "sys_io_driver.h"

SYS_DEVICE_TYPE_DECLARE(ESP_LED_STRIP, 0x0051)

/** @brief The LEDs' kind: the bytes of one LED and their order on the line. */
//#ref-enum @alias LED type
typedef enum led_strip_type_e {
  LED_STRIP_WS2812 = 0,       //@alias WS2812 / SK6812 (GRB) @description Three colours, green first: most strips
  LED_STRIP_WS2811 = 1,       //@alias WS2811 (RGB) @description Three colours, red first
  LED_STRIP_SK6812_RGBW = 2,  //@alias SK6812 RGBW @description Three colours, green first, and a white LED
} led_strip_type_e;

/** @brief CREATE's struct (wire format). */
typedef struct __attribute__((packed)) {
  sys_io_pin_t pin;    /**< Data line: a pin of the ESP itself, its index is the GPIO */
  uint16_t count;      /**< LEDs on the strip */
  uint8_t type;        /**< led_strip_type_e */
  uint8_t max_pct;     /**< Highest brightness, 1..100 %: what a brightness of 100 % gives */
} led_strip_cfg_t;

_Static_assert(sizeof(led_strip_cfg_t) == 6, "CREATE struct");

/** @brief No effect: the picture stands still. */
#define NO_EFFECT 0xFFu

/** @brief The effect's clock counts milliseconds times cycles a minute: this many are a cycle. */
#define CLOCK_CYCLE 60000

/** @brief The strip (the SYS_DEVICE_CTX). */
typedef struct {
  uint8_t id;
  led_strip_cfg_t cfg;
  sys_io_claim_t pin;
  sys_device_res_t strip_res;  // the memory and the data line as a resource of the device
  sys_device_timer_t timer;    // OP_TICK: runs while an effect does, or a picture waits
  led_strip_rgbw_t* picture;   // cfg.count LEDs, before the brightness
  led_out_t* out;
  uint8_t brightness;          // percent of cfg.max_pct
  bool due;                    // the picture is newer than what was sent
  uint8_t effect;              // led_effect_e, or NO_EFFECT
  int16_t speed_cpm;
  led_strip_rgbw_t color;      // the effect's
  int64_t clock;               // where the effect is, in 1/CLOCK_CYCLE of a cycle
  uint64_t stepped_ms;         // when the clock was moved
} led_strip_t;

#define SYS_DEVICE_CTX led_strip_t

/** @brief Bytes of one LED on the line. */
static uint32_t led_bytes(const led_strip_t* c) {
  return c->cfg.type == LED_STRIP_SK6812_RGBW ? 4u : 3u;
}

/** @brief One colour of an LED at `scale` of 10000. */
static uint8_t scaled(uint32_t value, uint32_t scale) {
  return (uint8_t)((value * scale + 5000u) / 10000u);
}

/** @brief Writes the picture to the frame of the data line: dimmed, in the order of the LEDs' kind. */
static void frame_fill(const led_strip_t* c) {
  const uint32_t scale = (uint32_t)c->brightness * c->cfg.max_pct;
  const bool has_white = c->cfg.type == LED_STRIP_SK6812_RGBW;
  uint8_t* to = led_out_frame(c->out);
  for (uint32_t i = 0; i < c->cfg.count; i++) {
    const led_strip_rgbw_t p = c->picture[i];
    const uint8_t r = scaled(p.red, scale);
    const uint8_t g = scaled(p.green, scale);
    *to++ = c->cfg.type == LED_STRIP_WS2811 ? r : g;
    *to++ = c->cfg.type == LED_STRIP_WS2811 ? g : r;
    *to++ = scaled(p.blue, scale);
    if (has_white) {
      *to++ = scaled(p.white, scale);
    }
  }
}

/**
 * @brief Sends the picture, or leaves it to the timer's next step while the last one is still on its way.
 * @return NULL, or the error of the data line: the picture stays due.
 */
static err_h show(led_strip_t* c) {
  c->due = true;
  if (led_out_busy(c->out)) {
    sys_device_timer_start(&c->timer, CONFIG_ESP_LED_STRIP_FRAME_MS);
    return NULL;
  }
  frame_fill(c);
  ERR_TRY(led_out_send(c->out));
  c->due = false;
  return NULL;
}

/** @brief Ends the effect: the picture is the caller's to draw in. */
static void effect_end(led_strip_t* c) {
  c->effect = NO_EFFECT;
}

/** @brief `count` LEDs from `first` on in one colour. */
static void paint(led_strip_t* c, uint32_t first, uint32_t count, led_strip_rgbw_t color) {
  for (uint32_t i = first; i < first + count; i++) {
    c->picture[i] = color;
  }
}

/** @brief Moves the effect's clock to now, and draws the effect as it is there. */
static void effect_step(led_strip_t* c) {
  const uint64_t now = board_time_uptime_ms();
  c->clock += (int64_t)(now - c->stepped_ms) * c->speed_cpm;
  c->stepped_ms = now;
  int64_t cycle = c->clock / CLOCK_CYCLE;
  int64_t rest = c->clock % CLOCK_CYCLE;
  if (rest < 0) {  // it runs backwards
    rest += CLOCK_CYCLE;
    cycle--;
  }
  const led_scene_t scene = {.count = c->cfg.count,
                             .phase = (uint16_t)(rest * LED_CYCLE / CLOCK_CYCLE),
                             .cycle = (uint32_t)cycle,
                             .color = c->color};
  led_effect_draw(c->effect, &scene, c->picture);
}

/** @brief Makes the picture dark, the effect ended: the caller shows it. */
static void darken(led_strip_t* c) {
  effect_end(c);
  paint(c, 0, c->cfg.count, (led_strip_rgbw_t){0});
}

/** @brief Dark now. */
static err_h go_dark(led_strip_t* c) {
  darken(c);
  return show(c);
}

/* ---- Own ops ---- */

/** @brief OWN_LED_STRIP OP_COLOR (write): the whole strip in one colour. */
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_COLOR) {
  effect_end(c);
  paint(c, 0, c->cfg.count, *args);
  return show(c);
}

/** @brief OWN_LED_STRIP OP_FILL (write): a run of LEDs in one colour, the others as they are. */
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_FILL) {
  ERR_CHECK_RANGE(args->first, 0, c->cfg.count - 1);
  ERR_CHECK_RANGE(args->count, 0, c->cfg.count - args->first);
  effect_end(c);
  paint(c, args->first, args->count, args->color);
  return show(c);
}

/** @brief OWN_LED_STRIP OP_LEVEL (write): a bar from the start of the strip, its last LED dimmed by the rest. */
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_LEVEL) {
  ERR_CHECK_RANGE(args->level_x10, 0, LED_STRIP_LEVEL_MAX);
  const led_strip_rgbw_t color = args->color;
  const uint32_t lit = (uint32_t)args->level_x10 * c->cfg.count;  // in 1/LED_STRIP_LEVEL_MAX of an LED
  const uint32_t whole = lit / LED_STRIP_LEVEL_MAX;
  effect_end(c);
  paint(c, 0, whole, color);
  paint(c, whole, c->cfg.count - whole, (led_strip_rgbw_t){0});
  if (whole < c->cfg.count) {
    c->picture[whole] = led_dimmed(color, (uint8_t)(lit % LED_STRIP_LEVEL_MAX * UINT8_MAX / LED_STRIP_LEVEL_MAX));
  }
  return show(c);
}

/** @brief OWN_LED_STRIP OP_EFFECT (write): starts an effect; the one that runs goes on with its new speed and colour. */
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_EFFECT) {
  ERR_CHECK(led_effect_known(args->effect), ERR_BAD_ARG);
  ERR_CHECK_RANGE(args->speed_cpm, -LED_STRIP_SPEED_MAX, LED_STRIP_SPEED_MAX);
  if (c->effect == args->effect) {
    effect_step(c);  // the time until now at the old speed
  } else {
    c->effect = args->effect;
    c->clock = 0;
    c->stepped_ms = board_time_uptime_ms();
  }
  c->speed_cpm = args->speed_cpm;
  c->color = args->color;
  effect_step(c);
  sys_device_timer_start(&c->timer, CONFIG_ESP_LED_STRIP_FRAME_MS);
  return show(c);
}

/** @brief OWN_LED_STRIP OP_BRIGHTNESS (read): percent of the strip's highest brightness. */
OP_DECLARE_READ(OWN_LED_STRIP, OP_BRIGHTNESS) {
  return CMD_REPLY(OWN_LED_STRIP, OP_BRIGHTNESS, c->brightness);
}

/** @brief OWN_LED_STRIP OP_BRIGHTNESS (write): dims everything, what is shown now too. */
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_BRIGHTNESS) {
  ERR_CHECK_RANGE(*args, 0, LED_STRIP_BRIGHTNESS_MAX);
  c->brightness = *args;
  return show(c);
}

/**
 * @brief OWN_LED_STRIP OP_OFF (write): dark, the effect ended; the brightness stays. The timer's next step shows it, so
 * what is drawn until then (by a program's other blocks) takes its place with no dark flash.
 */
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_OFF) {
  darken(c);
  c->due = true;
  sys_device_timer_start(&c->timer, CONFIG_ESP_LED_STRIP_FRAME_MS);
  return NULL;
}

/** @brief OWN_LED_STRIP OP_PIXELS (write): a run of LEDs, each its own colour. Shown once the part with `show` is there. */
OP_DECLARE_WRITE_TAIL(OWN_LED_STRIP, OP_PIXELS) {
  const uint32_t count = tail_len / (uint32_t)sizeof(led_strip_rgbw_t);
  ERR_CHECK(tail_len % sizeof(led_strip_rgbw_t) == 0 && args->show <= 1, ERR_BAD_ARG);
  ERR_CHECK_RANGE(args->first, 0, c->cfg.count - 1);
  ERR_CHECK_RANGE(count, 0, c->cfg.count - args->first);
  effect_end(c);
  memcpy(&c->picture[args->first], tail, tail_len);
  return args->show ? show(c) : NULL;
}

/** @brief OWN_LED_STRIP OP_TICK (write, LOCAL): the effect's next picture, or the one that waited. */
OP_DECLARE_WRITE(OWN_LED_STRIP, OP_TICK) {
  if (c->effect != NO_EFFECT) {
    if (led_out_busy(c->out)) {
      return NULL;  // a long strip: its next picture is drawn when it can go
    }
    effect_step(c);
    return show(c);
  }
  if (c->due) {
    return show(c);
  }
  sys_device_timer_stop(&c->timer);
  return NULL;
}

/* ---- Lifecycle ---- */

/** @brief CONTRACT_SYS_DEVICE OP_RESET (write): dark, at full brightness. */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET) {
  c->brightness = LED_STRIP_BRIGHTNESS_MAX;
  return go_dark(c);
}

/**
 * @brief SUSPEND, and the last state before REMOVE: the strip goes dark, and is so when this returns. The picture and the
 * effect stay for resume().
 * @param c The strip.
 * @return NULL, or the error of the data line.
 */
static err_h suspend(led_strip_t* c) {
  sys_device_timer_stop(&c->timer);
  ERR_TRY(led_out_wait(c->out));
  memset(led_out_frame(c->out), 0, c->cfg.count * led_bytes(c));
  ERR_TRY(led_out_send(c->out));
  return led_out_wait(c->out);
}

/**
 * @brief RESUME: shows the picture again; an effect goes on from where it was.
 * @param c The strip.
 * @return NULL, or the error of the data line.
 */
static err_h resume(led_strip_t* c) {
  if (c->effect != NO_EFFECT) {
    c->stepped_ms = board_time_uptime_ms();
    sys_device_timer_start(&c->timer, CONFIG_ESP_LED_STRIP_FRAME_MS);
  }
  return show(c);
}

/** @brief The strip's resource: closes the data line and frees the picture. After a failed create() too. */
static err_h strip_release(void* arg) {
  led_strip_t* c = arg;
  err_h err = led_out_close(c->out);
  board_mem_free(c->picture);
  c->out = NULL;
  c->picture = NULL;
  return err;
}

/**
 * @brief CREATE: checks the config, claims the pin, opens the data line and makes the strip dark (its LEDs may still show
 * what they got before the board started).
 * @param id The device id.
 * @param c The strip.
 * @param cfg The config.
 * @return NULL, ERR_RANGE, ERR_DEV_BAD_PIN, ERR_NO_MEM, or the error of the pin or of the data line.
 */
static err_h create(uint8_t id, led_strip_t* c, const led_strip_cfg_t* cfg) {
  ERR_CHECK_RANGE(cfg->count, 1, CONFIG_ESP_LED_STRIP_LEDS_MAX);
  ERR_CHECK_RANGE(cfg->type, LED_STRIP_WS2812, LED_STRIP_SK6812_RGBW);
  ERR_CHECK_RANGE(cfg->max_pct, 1, 100);
  ERR_CHECK(sys_io_pin_valid(cfg->pin), ERR_DEV_BAD_PIN, .id = id, .pin = cfg->pin.pin);
  c->id = id;
  c->cfg = *cfg;
  c->brightness = LED_STRIP_BRIGHTNESS_MAX;
  c->effect = NO_EFFECT;
  // Only the chip's own GPIO has it: the pin of an expander would be taken for the GPIO with its number.
  ERR_TRY(sys_device_require_op(id, cfg->pin.device, CONTRACT_IO_OP_FAST_DRIVE, CMD_DIR_READ));
  ERR_TRY(sys_io_claim_peripheral(id, &c->pin, cfg->pin));
  ERR_TRY(sys_device_res_add(id, &c->strip_res, strip_release, c));
  ERR_TRY(sys_device_timer_init(id, &c->timer, OWN_LED_STRIP_OP_TICK));
  const uint32_t size = cfg->count * (uint32_t)sizeof(led_strip_rgbw_t);
  c->picture = board_mem_calloc(size, BOARD_MEM_SPIRAM);
  ERR_CHECK(c->picture != NULL, ERR_NO_MEM, .size = size);
  ERR_TRY(led_out_open(id, cfg->pin.pin, cfg->count * led_bytes(c), &c->out));
  return show(c);
}

/** @brief The op table: the lifecycle reset and the strip's own ops. */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET),
    OP_ENTRY_W(OWN_LED_STRIP, OP_COLOR),       OP_ENTRY_W(OWN_LED_STRIP, OP_FILL),
    OP_ENTRY_W(OWN_LED_STRIP, OP_LEVEL),       OP_ENTRY_W(OWN_LED_STRIP, OP_EFFECT),
    OP_ENTRY(OWN_LED_STRIP, OP_BRIGHTNESS),    OP_ENTRY_W(OWN_LED_STRIP, OP_OFF),
    OP_ENTRY_W(OWN_LED_STRIP, OP_PIXELS),      OP_ENTRY_W(OWN_LED_STRIP, OP_TICK),
};

SYS_DEVICE_TYPE_DEFINE(ESP_LED_STRIP, led_strip_cfg_t, create, suspend, resume, k_ops)
