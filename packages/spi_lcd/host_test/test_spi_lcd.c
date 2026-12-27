/**
 * @file test_spi_lcd.c
 * @brief Host tests of the SPI display (device_spi_lcd.md): a command never goes out while a FLUSH has the bus and the
 *        data/command pin, and CREATE takes only a config it can run.
 */
#include "board_timer.h"
#include "host_err.h"
#include "iotest.h"
#include "sys_display_contract/sys_display_contract.h"
#include "tspi_bus.h"

#define GPIO 1u
#define BUS  2u
#define LCD  5u

#define DEVICE_SPI_LCD_TYPE_ID 0x0050u
#define PIN_CS                 1u
#define PIN_DC                 2u

/** @brief How long the queued pixels stay on the bus. */
#define FLUSH_MS 5u

static board_timer_t s_pixels;  /**< Ends the queued transfer, as the bus's interrupt does */
static spi_xfer_t s_queued;     /**< The transfer it ends */
static uint32_t s_done;         /**< Ends the FLUSH's caller got */
static uint32_t s_early;        /**< Transfers sent, or DC moved, while the pixels were on the bus */
static uint32_t s_xfers_before; /**< tspi_xfer_calls when they were queued */

static void on_done(void* ctx) {
  (void)ctx;
  s_done++;
}

/** @brief The last pixel is sent: nothing else may have used the bus or moved DC off "data" until now. */
static void on_pixels_sent(void* ctx) {
  (void)ctx;
  s_early += tspi_xfer_calls - s_xfers_before;
  s_early += tgpio_pins[GPIO][PIN_DC].level != 1u ? 1u : 0u;
  s_queued.done(s_queued.ctx);
}

static display_cfg_t config(void) {
  return (display_cfg_t){.bus = BUS,
                         .freq_hz = 20000000,
                         .cs = pin_of(GPIO, PIN_CS),
                         .dc = pin_of(GPIO, PIN_DC),
                         .reset = SYS_IO_PIN_NONE,
                         .backlight = SYS_IO_PIN_NONE,
                         .brightness_default = SYS_DISPLAY_BRIGHTNESS_MAX,
                         .width = 240,
                         .height = 320,
                         .panel = SYS_DISPLAY_PANEL_ILI9341,
                         .flags = SYS_DISPLAY_FLAG_READABLE};
}

static err_h create_lcd(display_cfg_t cfg) {
  return create_raw(LCD, DEVICE_SPI_LCD_TYPE_ID, 0, &cfg, sizeof cfg);
}

/** @brief FLUSH of 16 pixels; `ends` says whether they ever leave the bus. */
static void flush(bool ends) {
  static const uint8_t pixels[32];
  const display_window_t window = {.x1 = 0, .y1 = 0, .x2 = 15, .y2 = 0};
  TEST_ASSERT_NULL(sys_display_flush(LCD, pixels, sizeof pixels, &window, on_done, NULL));
  TEST_ASSERT_EQUAL_PTR(pixels, tspi_last_xfer.tx);
  s_queued = tspi_last_xfer;
  s_xfers_before = tspi_xfer_calls;
  if (ends) {
    board_timer_once(&s_pixels, FLUSH_MS);
  }
}

static err_h health(display_health_t* out) {
  return SYS_DISPLAY_READ(LCD, OP_HEALTH, out);
}

void setUp(void) {
  dev_setup();
  io_reset();
  tspi_reset();
  s_done = s_early = 0;
  board_timer_init(&s_pixels, on_pixels_sent, NULL);
  mk_gpio(GPIO, TGPIO_TYPE_ID, (tgpio_cfg_t){.count = 8});
  TEST_ASSERT_NULL(create_raw(BUS, TSPI_BUS_TYPE_ID, 0, NULL, 0));
}

void tearDown(void) {
  dev_teardown();
  board_timer_stop(&s_pixels);
}

/** @brief A flush, then `op` at once: `op` waits for the pixels to leave the bus, and the flush's end is told once. */
static void after_the_flush(err_h (*op)(void)) {
  flush(true);
  TEST_ASSERT_NULL(op());
  TEST_ASSERT_EQUAL_UINT32(1, s_done);
  TEST_ASSERT_EQUAL_UINT32(0, s_early);
  TEST_ASSERT_GREATER_THAN_UINT32(s_xfers_before, tspi_xfer_calls);
}

static err_h op_health(void) {
  display_health_t h;
  return health(&h);
}

static err_h op_suspend(void) {
  return SYS_DEVICE_SET(LCD, CONTRACT_SYS_DEVICE, OP_SUSPEND);
}

static err_h op_reset(void) {
  return SYS_DEVICE_SET(LCD, CONTRACT_SYS_DEVICE, OP_RESET);
}

static err_h op_remove(void) {
  return SYS_DEVICE_SET(LCD, CONTRACT_SYS_DEVICE, OP_REMOVE);
}

void test_health_waits_for_the_flush_on_the_bus(void) {
  TEST_ASSERT_NULL(create_lcd(config()));
  after_the_flush(op_health);
  tgpio_fast_half = true;  // no fast drive of DC: the pixels go alone, not in a batch with their window
  TEST_ASSERT_NULL(op_remove());
  TEST_ASSERT_NULL(create_lcd(config()));
  s_done = 0;
  after_the_flush(op_health);
}

void test_suspend_waits_for_the_flush_on_the_bus(void) {
  TEST_ASSERT_NULL(create_lcd(config()));
  after_the_flush(op_suspend);
}

void test_remove_waits_for_the_flush_on_the_bus(void) {
  TEST_ASSERT_NULL(create_lcd(config()));
  after_the_flush(op_remove);
}

void test_reset_waits_for_the_flush_on_the_bus(void) {
  TEST_ASSERT_NULL(create_lcd(config()));
  after_the_flush(op_reset);
}

void test_health_of_an_unreadable_panel_does_not_wait(void) {
  display_cfg_t cfg = config();
  cfg.flags = 0;
  TEST_ASSERT_NULL(create_lcd(cfg));
  flush(true);
  display_health_t h;
  TEST_ASSERT_NULL(health(&h));
  TEST_ASSERT_EQUAL_UINT8(SYS_DISPLAY_HEALTH_UNKNOWN, h.health);
  TEST_ASSERT_EQUAL_UINT32(0, s_done);
}

void test_a_flush_that_never_ends_fails_health_and_suspend_but_not_reset(void) {
  TEST_ASSERT_NULL(create_lcd(config()));
  flush(false);
  display_health_t h;
  TEST_ASSERT_ERR_ROOT(ERR_DISPLAY_FLUSH_TIMEOUT, health(&h));
  TEST_ASSERT_ERR_ROOT(ERR_DISPLAY_FLUSH_TIMEOUT, op_suspend());
  TEST_ASSERT_EQUAL_UINT32(s_xfers_before, tspi_xfer_calls);
  TEST_ASSERT_NULL(SYS_DEVICE_SET(LCD, CONTRACT_SYS_DEVICE, OP_RESUME));

  TEST_ASSERT_NULL(op_reset());
  s_queued.done(s_queued.ctx);  // its end after the reset is nobody's
  TEST_ASSERT_EQUAL_UINT32(0, s_done);
  flush(true);
  host_ms(2 * FLUSH_MS);
  TEST_ASSERT_EQUAL_UINT32(1, s_done);
}

void test_create_refuses_a_config_it_cannot_run(void) {
  display_cfg_t cfg = config();
  cfg.orientation = SYS_DISPLAY_ORIENTATION_270 + 1u;
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, create_lcd(cfg));
  cfg = config();
  cfg.brightness_default = SYS_DISPLAY_BRIGHTNESS_MAX + 1u;
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, create_lcd(cfg));
  cfg = config();
  cfg.flags = SYS_DISPLAY_FLAGS_ALL + 1u;
  TEST_ASSERT_ERR_ROOT(ERR_BAD_ARG, create_lcd(cfg));
  cfg = config();
  cfg.panel = SYS_DISPLAY_PANEL_ST7735;
  TEST_ASSERT_ERR_ROOT(ERR_RANGE, create_lcd(cfg));
  TEST_ASSERT_EQUAL_UINT32(0, tspi_attach_calls);

  cfg = config();
  cfg.orientation = SYS_DISPLAY_ORIENTATION_270;
  TEST_ASSERT_NULL(create_lcd(cfg));
  display_geometry_t g;
  TEST_ASSERT_NULL(SYS_DISPLAY_READ(LCD, OP_GEOMETRY, &g));
  TEST_ASSERT_EQUAL_UINT16(320, g.width);
  TEST_ASSERT_EQUAL_UINT16(240, g.height);
}
