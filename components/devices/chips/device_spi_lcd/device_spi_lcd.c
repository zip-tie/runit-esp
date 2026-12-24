/**
 * @file device_spi_lcd.c
 * @brief device_spi_lcd: SPI display driver (MIPI DCS) for sys_display_contract. One driver for several panels: the
 *        panel (display_cfg_t.panel) selects its init table (ILI9341 or ST7789) and base MADCTL. The tables come from
 *        the ESP-IDF spi_master/lcd example (ESP-WROVER-KIT); the order follows LVGL lv_lcd_generic_mipi: reset,
 *        SLPOUT, table.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "board_time.h"
#include "sys_device_driver.h"
#include "sys_display_contract/sys_display_contract.h"
#include "sys_io_contract.h"
#include "sys_io_driver.h"
#include "sys_spi_contract/sys_spi_contract.h"

SYS_DEVICE_TYPE_DECLARE(DEVICE_SPI_LCD, 0x0050)

#define FLUSH_BATCH_DEPTH 6u     /**< CASET(2) + RASET(2) + RAMWR(1) + pixels(1) */
#define LCD_FLUSH_MAX     12800u /**< Largest FLUSH (bytes): 20 lines of 320 px in RGB565 */

/* MIPI DCS commands */
#define CMD_SWRESET 0x01u
#define CMD_SLPIN 0x10u
#define CMD_SLPOUT 0x11u
#define CMD_INVOFF 0x20u
#define CMD_INVON 0x21u
#define CMD_DISPOFF 0x28u
#define CMD_DISPON 0x29u
#define CMD_RDDPM 0x0Au
#define CMD_CASET 0x2Au
#define CMD_RASET 0x2Bu
#define CMD_RAMWR 0x2Cu
#define CMD_MADCTL 0x36u
#define CMD_COLMOD 0x3Au

#define COLMOD_RGB565 0x55u

/* RDDPM bits: out of sleep, display on */
#define RDDPM_SLPOUT 0x10u
#define RDDPM_DISPON 0x04u

/* MADCTL bits */
#define MADCTL_MY 0x80u
#define MADCTL_MX 0x40u
#define MADCTL_MV 0x20u
#define MADCTL_BGR 0x08u

/* Timings from the ILI9341 / ST7789 datasheets, in ms: reset pulse, and the wait after reset, SLPOUT and SLPIN */
#define RESET_PULSE_MS 10u
#define WAKE_MS 120u

/* Most data bytes of one panel command (the gamma tables) */
#define LCD_DATA_MAX 15u

/** @brief One panel command: opcode, number of data bytes, the data. */
typedef struct {
    uint8_t cmd;                /**< Command opcode */
    uint8_t len;                /**< Data bytes used in data */
    uint8_t data[LCD_DATA_MAX]; /**< Data bytes */
} lcd_cmd_t;

/** @brief Init sequence and RAM geometry of one panel controller. */
typedef struct {
    const lcd_cmd_t *init; /**< Panel commands sent after SLPOUT (power, gamma) */
    uint8_t init_len;      /**< Number of entries in init */
    uint16_t ram_w;        /**< Panel RAM width, orientation 0 */
    uint16_t ram_h;        /**< Panel RAM height, orientation 0 */
    uint8_t madctl;        /**< MADCTL for orientation 0, before the module flags */
} lcd_panel_t;

/** @brief ILI9341 init table, sent after SLPOUT. */
static const lcd_cmd_t k_ili9341_init[] = {
    {0xCF, 3, {0x00, 0x83, 0x30}},             /* Power control B */
    {0xED, 4, {0x64, 0x03, 0x12, 0x81}},       /* Power on sequence */
    {0xE8, 3, {0x85, 0x01, 0x79}},             /* Driver timing control A */
    {0xCB, 5, {0x39, 0x2C, 0x00, 0x34, 0x02}}, /* Power control A */
    {0xF7, 1, {0x20}},                         /* Pump ratio */
    {0xEA, 2, {0x00, 0x00}},                   /* Driver timing control B */
    {0xC0, 1, {0x26}},                         /* Power control 1 */
    {0xC1, 1, {0x11}},                         /* Power control 2 */
    {0xC5, 2, {0x35, 0x3E}},                   /* VCOM control 1 */
    {0xC7, 1, {0xBE}},                         /* VCOM control 2 */
    {0xB1, 2, {0x00, 0x1B}},                   /* Frame rate 70 Hz */
    {0xF2, 1, {0x08}},                         /* 3 gamma off */
    {0x26, 1, {0x01}},                         /* Gamma curve 1 */
    {0xE0,
     15,
     {0x1F, 0x1A, 0x18, 0x0A, 0x0F, 0x06, 0x45, 0x87, 0x32, 0x0A, 0x07, 0x02, 0x07, 0x05,
      0x00}}, /* Positive gamma */
    {0xE1,
     15,
     {0x00, 0x25, 0x27, 0x05, 0x10, 0x09, 0x3A, 0x78, 0x4D, 0x05, 0x18, 0x0D, 0x38, 0x3A,
      0x1F}},                            /* Negative gamma */
    {0xB7, 1, {0x07}},                   /* Entry mode */
    {0xB6, 4, {0x0A, 0x82, 0x27, 0x00}}, /* Display function control */
};

/** @brief ST7789 init table, sent after SLPOUT. */
static const lcd_cmd_t k_st7789_init[] = {
    {0xB2, 5, {0x0C, 0x0C, 0x00, 0x33, 0x33}}, /* Porch */
    {0xB7, 1, {0x45}},                         /* Gate control */
    {0xBB, 1, {0x2B}},                         /* VCOM */
    {0xC0, 1, {0x2C}},                         /* LCM control */
    {0xC2, 2, {0x01, 0xFF}},                   /* VDV and VRH enable */
    {0xC3, 1, {0x11}},                         /* VRH */
    {0xC4, 1, {0x20}},                         /* VDV */
    {0xC6, 1, {0x0F}},                         /* Frame rate 60 Hz */
    {0xD0, 2, {0xA4, 0xA1}},                   /* Power control 1 */
    {0xE0,
     14,
     {0xD0, 0x00, 0x05, 0x0E, 0x15, 0x0D, 0x37, 0x43, 0x47, 0x09, 0x15, 0x12, 0x16,
      0x19}}, /* Positive gamma */
    {0xE1,
     14,
     {0xD0, 0x00, 0x05, 0x0D, 0x0C, 0x06, 0x2D, 0x44, 0x40, 0x0E, 0x1C, 0x18, 0x16,
      0x19}}, /* Negative gamma */
};

/** @brief Number of elements of the static array a, as uint8_t. */
#define COUNT(a) ((uint8_t)(sizeof(a) / sizeof((a)[0])))

/**
 * @brief Panel table, indexed by sys_display_panel_e. Only ILI9341 and ST7789 have one; create refuses the other
 * panels with ERR_RANGE. MADCTL for orientation 0: ILI9341 as in Adafruit (MX), ST7789 as in esp_lcd (0).
 */
static const lcd_panel_t k_panels[] = {
    [SYS_DISPLAY_PANEL_ILI9341] = {k_ili9341_init, COUNT(k_ili9341_init), 240, 320, MADCTL_MX},
    [SYS_DISPLAY_PANEL_ST7789] = {k_st7789_init, COUNT(k_st7789_init), 240, 320, 0},
};

/** @brief Driver context of one LCD (SYS_DEVICE_CTX). */
typedef struct {
    display_cfg_t cfg;
    const lcd_panel_t *panel;
    sys_spi_dev_t spi;
    sys_io_claim_t cs;
    sys_io_claim_t dc;
    sys_io_claim_t rst;
    sys_io_claim_t bl;
    uint8_t orientation; /**< Current orientation (sys_display_orientation_e) */
    uint16_t brightness; /**< Brightness set by the user, 0 .. SYS_DISPLAY_BRIGHTNESS_MAX */
    uint8_t id;          /**< Device ID, used in error values */
    uint32_t busy;       /**< A FLUSH is in progress (0/1), until its done from the ISR; 32-bit atomic access only */
    bool caset_valid;    /**< The last X window (CASET) is the one set in the panel register */
    bool raset_valid;    /**< The last Y window (RASET) is the one set in the panel register */
    uint16_t last_x1;    /**< Last CASET start, panel RAM */
    uint16_t last_x2;    /**< Last CASET end, panel RAM */
    uint16_t last_y1;    /**< Last RASET start, panel RAM */
    uint16_t last_y2;    /**< Last RASET end, panel RAM */
    io_fast_drive_t dc_fast;         /**< Fast DC drive for the ISR (OP_FAST_DRIVE); zero without the batch path */
    display_flush_done_f flush_done; /**< User done callback of the current FLUSH */
    void *flush_ctx;                 /**< done_ctx of the current FLUSH */
} lcd_t;
#define SYS_DEVICE_CTX lcd_t

/**
 * @brief Whether a pin reference is unused (SYS_IO_PIN_NONE).
 * @param p Pin reference from the config
 * @return true when the pin is not used
 */
static bool pin_none(sys_io_pin_t p)
{
    return p.device == SYS_IO_PIN_NONE_DEVICE;
}

/**
 * @brief Waits until the FLUSH in progress, if any, has left the bus. DC belongs to its transfers until then: a command
 * would send the rest of the pixels as commands. No other FLUSH starts meanwhile: a device's ops run one at a time.
 * @param c Driver context
 * @return NULL, or ERR_DISPLAY_FLUSH_TIMEOUT when it does not end within the bus's longest wait
 */
static err_h flush_end(const lcd_t *c)
{
    const uint64_t since_ms = board_time_uptime_ms();
    while (__atomic_load_n(&c->busy, __ATOMIC_ACQUIRE) != 0u) {
        ERR_CHECK(board_time_uptime_ms() - since_ms < SYS_SPI_WAIT_MAX_MS, ERR_DISPLAY_FLUSH_TIMEOUT, .id = c->id,
                  .timeout_ms = SYS_SPI_WAIT_MAX_MS);
        board_time_delay_ms(1);
    }
    return NULL;
}

/**
 * @brief Sends a command: DC low, the opcode byte, DC high, then the data when there is any. DC is left high.
 * Only with no FLUSH on the bus (flush_end).
 * @param c    Driver context
 * @param op   Command opcode
 * @param data Data bytes, read only when len is not 0
 * @param len  Number of data bytes
 * @return NULL on success, else the IO or bus error
 */
static err_h cmd(lcd_t *c, uint8_t op, const uint8_t *data, size_t len)
{
    ERR_TRY(sys_io_claim_drive(&c->dc, false));
    ERR_TRY(sys_spi_write(&c->spi, &op, 1));
    ERR_TRY(sys_io_claim_drive(&c->dc, true));
    if (len > 0) {
        ERR_TRY(sys_spi_write(&c->spi, data, len));
    }
    return NULL;
}

/**
 * @brief Sends a command with one data byte.
 * @param c     Driver context
 * @param op    Command opcode
 * @param value Data byte
 * @return NULL on success, else the error of cmd
 */
static err_h cmd_byte(lcd_t *c, uint8_t op, uint8_t value)
{
    return cmd(c, op, &value, 1);
}

/**
 * @brief Sets the backlight PWM duty (inverted for SYS_DISPLAY_FLAG_BL_ACTIVE_LOW).
 * Does nothing without a backlight pin.
 * @param c    Driver context
 * @param duty Duty, 0 .. SYS_DISPLAY_BRIGHTNESS_MAX, before inversion
 * @return NULL on success, else the IO error
 */
static err_h backlight(lcd_t *c, uint16_t duty)
{
    if (pin_none(c->cfg.backlight)) {
        return NULL;
    }
    uint32_t d = duty;
    if ((c->cfg.flags & SYS_DISPLAY_FLAG_BL_ACTIVE_LOW) != 0) {
        d = SYS_DISPLAY_BRIGHTNESS_MAX - d;
    }
    return SYS_IO_WRITE(c->cfg.backlight, OP_PWM_DUTY, .duty = d);
}

/**
 * @brief Builds MADCTL: the panel's base value XOR the rotation bits XOR the module's mirror bits, OR BGR.
 * The rotation direction is the one of lv_display_set_rotation in LVGL (lv_lcd_generic_mipi):
 * 90 = MV|MY, 180 = MX|MY, 270 = MV|MX.
 * @param c Driver context
 * @return The MADCTL byte for the current orientation
 */
static uint8_t madctl(const lcd_t *c)
{
    static const uint8_t k_rotation[4] = {
        0,
        MADCTL_MV | MADCTL_MY,
        MADCTL_MY | MADCTL_MX,
        MADCTL_MV | MADCTL_MX,
    };
    const uint8_t flags = c->cfg.flags;
    uint8_t m = c->panel->madctl ^ k_rotation[c->orientation];
    m ^= (flags & SYS_DISPLAY_FLAG_MIRROR_X) != 0 ? MADCTL_MX : 0u;
    m ^= (flags & SYS_DISPLAY_FLAG_MIRROR_Y) != 0 ? MADCTL_MY : 0u;
    m |= (flags & SYS_DISPLAY_FLAG_BGR) != 0 ? MADCTL_BGR : 0u;
    return m;
}

/**
 * @brief Resets the panel: a hardware reset pulse on the reset pin, or SWRESET when there is no reset pin;
 * then waits for the panel to start.
 * @param c Driver context
 * @return NULL on success, else the IO or bus error
 */
static err_h panel_reset(lcd_t *c)
{
    if (pin_none(c->cfg.reset)) {
        ERR_TRY(cmd(c, CMD_SWRESET, NULL, 0));
    } else {
        ERR_TRY(sys_io_claim_drive(&c->rst, false));
        board_time_delay_ms(RESET_PULSE_MS);
        ERR_TRY(sys_io_claim_drive(&c->rst, true));
    }
    board_time_delay_ms(WAKE_MS);
    return NULL;
}

/**
 * @brief Full panel initialization: reset, SLPOUT, the panel's init table, COLMOD, inversion, MADCTL, DISPON.
 * @param c Driver context
 * @return NULL on success, else the first error
 */
static err_h panel_init(lcd_t *c)
{
    ERR_TRY(panel_reset(c));
    ERR_TRY(cmd(c, CMD_SLPOUT, NULL, 0));
    board_time_delay_ms(WAKE_MS);
    for (uint8_t i = 0; i < c->panel->init_len; i++) {
        const lcd_cmd_t *k = &c->panel->init[i];
        ERR_TRY(cmd(c, k->cmd, k->data, k->len));
    }
    ERR_TRY(cmd_byte(c, CMD_COLMOD, COLMOD_RGB565));
    const bool invert = (c->cfg.flags & SYS_DISPLAY_FLAG_INVERT) != 0;
    ERR_TRY(cmd(c, invert ? CMD_INVON : CMD_INVOFF, NULL, 0));
    ERR_TRY(cmd_byte(c, CMD_MADCTL, madctl(c)));
    return cmd(c, CMD_DISPON, NULL, 0);
}

/**
 * @brief RESET: lets the FLUSH in progress end, then re-initializes the panel with the current orientation and
 * brightness. A transfer that does not end keeps nothing from the reset: busy is cleared, so its ISR does not call its
 * done any more.
 * @param c    Driver context
 * @param args Unused
 * @param out  Unused
 * @return NULL on success, else the first error
 */
OP_DECLARE_WRITE(CONTRACT_SYS_DEVICE, OP_RESET)
{
    (void)args;
    (void)out;
    err_free(flush_end(c));
    __atomic_store_n(&c->busy, 0u, __ATOMIC_RELAXED);  // an ISR arriving after this does nothing
    c->caset_valid = false;
    c->raset_valid = false;
    ERR_TRY(panel_init(c));
    return backlight(c, c->brightness);
}

/**
 * @brief Puts the panel to sleep once the FLUSH in progress has ended: DISPOFF, SLPIN, then waits.
 * @param c Driver context
 * @return NULL on success, else the first error
 */
static err_h panel_sleep(lcd_t *c)
{
    ERR_TRY(flush_end(c));
    ERR_TRY(cmd(c, CMD_DISPOFF, NULL, 0));
    ERR_TRY(cmd(c, CMD_SLPIN, NULL, 0));
    board_time_delay_ms(WAKE_MS);
    return NULL;
}

/**
 * @brief Suspends the display: backlight off and the panel asleep; one failing does not keep the other from it.
 * @param c Driver context
 * @return NULL on success, else the first error
 */
static err_h suspend(lcd_t *c)
{
    err_h err = NULL;
    ERR_KEEP_FIRST(err, backlight(c, 0));
    ERR_KEEP_FIRST(err, panel_sleep(c));
    return err;
}

/**
 * @brief Resumes the panel: SLPOUT, DISPON, then the default brightness from the config.
 * Forgets the cached CASET and RASET windows.
 * @param c Driver context
 * @return NULL on success, else the first error
 */
static err_h resume(lcd_t *c)
{
    c->caset_valid = false;
    c->raset_valid = false;
    ERR_TRY(cmd(c, CMD_SLPOUT, NULL, 0));
    board_time_delay_ms(WAKE_MS);
    ERR_TRY(cmd(c, CMD_DISPON, NULL, 0));
    c->brightness = c->cfg.brightness_default;
    return backlight(c, c->brightness);
}

/**
 * @brief Whether the glass window, with its offset, fits in the panel RAM. The dc pin is required.
 * @param cfg Display config
 * @param p   Panel the config is checked against
 * @return true when the config can be used
 */
static bool cfg_fits(const display_cfg_t *cfg, const lcd_panel_t *p)
{
    return !pin_none(cfg->dc) && cfg->width > 0 && cfg->height > 0 &&
           (uint32_t)cfg->offset_x + cfg->width <= p->ram_w &&
           (uint32_t)cfg->offset_y + cfg->height <= p->ram_h;
}

/**
 * @brief Claims the pins: cs as a peripheral, dc and reset as outputs (high), backlight as PWM.
 * @param id  Device ID
 * @param c   Driver context
 * @param cfg Display config with the pins
 * @return NULL on success, else the IO error
 */
static err_h claim_pins(uint8_t id, lcd_t *c, const display_cfg_t *cfg)
{
    ERR_TRY(sys_io_claim_peripheral(id, &c->cs, cfg->cs));
    ERR_TRY(sys_io_claim_output(id, &c->dc, cfg->dc, true));
    ERR_TRY(sys_io_claim_output(id, &c->rst, cfg->reset, true));
    return sys_io_claim(id, &c->bl, cfg->backlight, SYS_IO_MODE_PWM, 0, 0);
}

/**
 * @brief Creates the device: checks the config, claims the pins, attaches to the SPI bus, initializes the panel.
 * The flush is queued as one batch when the dc pin has fast drive and the bus accepts queued batches.
 * @param id  Device ID
 * @param c   Driver context to fill
 * @param cfg Display config (display_cfg_t)
 * @return NULL on success, else the first error
 */
static err_h create(uint8_t id, lcd_t *c, const display_cfg_t *cfg)
{
    ERR_CHECK_RANGE(cfg->panel, 0, COUNT(k_panels) - 1);
    ERR_CHECK_RANGE(cfg->orientation, 0, SYS_DISPLAY_ORIENTATION_270);
    ERR_CHECK_RANGE(cfg->brightness_default, 0, SYS_DISPLAY_BRIGHTNESS_MAX);
    ERR_CHECK((cfg->flags & ~SYS_DISPLAY_FLAGS_ALL) == 0, ERR_BAD_ARG);
    const lcd_panel_t *p = &k_panels[cfg->panel];
    ERR_CHECK(cfg_fits(cfg, p), ERR_BAD_ARG);
    c->cfg = *cfg;
    c->panel = p;
    c->orientation = cfg->orientation;
    c->brightness = cfg->brightness_default;
    c->id = id;
    __atomic_store_n(&c->busy, 0u, __ATOMIC_RELAXED);
    ERR_TRY(claim_pins(id, c, cfg));
    bool batch_fast = false;
    if (sys_io_claim_fast_drive(&c->dc, &c->dc_fast)) {
        err_h batch_err = sys_device_require_op(id, cfg->bus, CONTRACT_SPI_OP_QUEUE_BATCH, CMD_DIR_WRITE);
        if (batch_err == NULL) {
            batch_fast = true;
        } else {
            err_free(batch_err);
            c->dc_fast = (io_fast_drive_t){0};
        }
    }
    const spi_attach_args_t attach = {
        .cs = pin_none(cfg->cs) ? SYS_SPI_CS_NONE : cfg->cs.pin,
        .mode = cfg->spi_mode,
        .queue_depth = batch_fast ? FLUSH_BATCH_DEPTH : 1u,
        .clock_Hz = cfg->freq_hz,
    };
    ERR_TRY(sys_spi_dev_attach(id, &c->spi, cfg->bus, &attach));
    ERR_TRY(panel_init(c));
    return backlight(c, c->brightness);
}

/**
 * @brief Glass size in the current orientation: width and height are swapped at 90 and 270 degrees.
 * @param c       Driver context
 * @param[out] w  Width in pixels
 * @param[out] h  Height in pixels
 */
static void size_now(const lcd_t *c, uint16_t *w, uint16_t *h)
{
    const bool turned = (c->orientation & 1u) != 0;
    *w = turned ? c->cfg.height : c->cfg.width;
    *h = turned ? c->cfg.width : c->cfg.height;
}

/**
 * @brief GEOMETRY read: the glass size in the current orientation, the pixel format (RGB565, high byte first)
 * and the largest flush in bytes.
 * @param c    Driver context
 * @param args Unused
 * @param[out] out Reply: width, height, format, flush_max
 * @return The reply from CMD_REPLY
 */
OP_DECLARE_READ(CONTRACT_DISPLAY, OP_GEOMETRY)
{
    uint16_t w;
    uint16_t h;
    size_now(c, &w, &h);
    return CMD_REPLY(CONTRACT_DISPLAY, OP_GEOMETRY, .width = w, .height = h,
                     .format = SYS_DISPLAY_FORMAT_RGB565_SWAPPED,
                     .flush_max = LCD_FLUSH_MAX);
}

/**
 * @brief ORIENTATION read: the current orientation.
 * @param c    Driver context
 * @param args Unused
 * @param[out] out Reply: orientation
 * @return The reply from CMD_REPLY
 */
OP_DECLARE_READ(CONTRACT_DISPLAY, OP_ORIENTATION)
{
    return CMD_REPLY(CONTRACT_DISPLAY, OP_ORIENTATION, .orientation = c->orientation);
}

/**
 * @brief ORIENTATION write: the range is 0..3 (ERR_RANGE otherwise). Refused with ERR_DISPLAY_FLUSH_BUSY while a
 * FLUSH is in flight. Stores the orientation and sets MADCTL for it.
 * @param c    Driver context
 * @param args New orientation (sys_display_orientation_e)
 * @param[out] out Unused
 * @return NULL on success, else the error
 */
OP_DECLARE_WRITE(CONTRACT_DISPLAY, OP_ORIENTATION)
{
    ERR_CHECK_RANGE(args->orientation, 0, SYS_DISPLAY_ORIENTATION_270);
    if (__atomic_load_n(&c->busy, __ATOMIC_ACQUIRE)) {
        return ERR_NEW(ERR_DISPLAY_FLUSH_BUSY, .id = c->id);
    }
    c->orientation = args->orientation;
    c->caset_valid = false;
    c->raset_valid = false;
    return cmd_byte(c, CMD_MADCTL, madctl(c));
}

/**
 * @brief BACKLIGHT read: the brightness set by the user, not inverted for SYS_DISPLAY_FLAG_BL_ACTIVE_LOW.
 * @param c    Driver context
 * @param args Unused
 * @param[out] out Reply: brightness_duty
 * @return The reply from CMD_REPLY
 */
OP_DECLARE_READ(CONTRACT_DISPLAY, OP_BACKLIGHT)
{
    return CMD_REPLY(CONTRACT_DISPLAY, OP_BACKLIGHT, .brightness_duty = c->brightness);
}

/**
 * @brief BACKLIGHT write: the range is 0..SYS_DISPLAY_BRIGHTNESS_MAX (ERR_RANGE otherwise). Stores the brightness
 * and sets the PWM duty.
 * @param c    Driver context
 * @param args New brightness_duty
 * @param[out] out Unused
 * @return NULL on success, else the error
 */
OP_DECLARE_WRITE(CONTRACT_DISPLAY, OP_BACKLIGHT)
{
    ERR_CHECK_RANGE(args->brightness_duty, 0, SYS_DISPLAY_BRIGHTNESS_MAX);
    c->brightness = args->brightness_duty;
    return backlight(c, c->brightness);
}

/**
 * @brief Reads the power mode (RDDPM): DC low, the command, then one reply byte. On a bus error DC stays low;
 * the next command sets DC itself.
 * @param c          Driver context
 * @param[out] mode  Power mode byte from the panel
 * @return NULL on success, else the bus or IO error
 */
static err_h read_power_mode(lcd_t *c, uint8_t *mode)
{
    const uint8_t op = CMD_RDDPM;
    ERR_TRY(sys_io_claim_drive(&c->dc, false));
    ERR_TRY(sys_spi_write_read(&c->spi, &op, 1, mode, 1));
    return sys_io_claim_drive(&c->dc, true);
}

/**
 * @brief Health from the RDDPM byte: all zeros or all ones means no answer; both SLPOUT and DISPON set means OK,
 * anything else means RESTARTED.
 * @param mode RDDPM reply byte
 * @return SYS_DISPLAY_HEALTH_NO_ANSWER, SYS_DISPLAY_HEALTH_OK or SYS_DISPLAY_HEALTH_RESTARTED
 */
static uint8_t health_of(uint8_t mode)
{
    const uint8_t awake = RDDPM_SLPOUT | RDDPM_DISPON;
    if (mode == 0x00u || mode == 0xFFu) {
        return SYS_DISPLAY_HEALTH_NO_ANSWER;
    }
    return (mode & awake) == awake ? SYS_DISPLAY_HEALTH_OK : SYS_DISPLAY_HEALTH_RESTARTED;
}

/**
 * @brief HEALTH read: UNKNOWN without SYS_DISPLAY_FLAG_READABLE; otherwise the health from RDDPM, read once the FLUSH
 * in progress has ended.
 * @param c    Driver context
 * @param args Unused
 * @param[out] out Reply: health and power_mode
 * @return The reply from CMD_REPLY, the bus error of the RDDPM read, or the error of flush_end
 */
OP_DECLARE_READ(CONTRACT_DISPLAY, OP_HEALTH)
{
    uint8_t mode = 0;
    uint8_t health = SYS_DISPLAY_HEALTH_UNKNOWN;
    if ((c->cfg.flags & SYS_DISPLAY_FLAG_READABLE) != 0) {
        ERR_TRY(flush_end(c));
        ERR_TRY(read_power_mode(c, &mode));
        health = health_of(mode);
    }
    return CMD_REPLY(CONTRACT_DISPLAY, OP_HEALTH, .health = health, .power_mode = mode);
}

/**
 * @brief Whether a flush window lies within the current orientation, and its length is the window's RGB565 byte
 * count within flush_max.
 * @param c Driver context
 * @param a Flush arguments
 * @return true when the window and the length are valid
 */
static bool window_ok(const lcd_t *c, const display_flush_args_t *a)
{
    const display_window_t *w = &a->window;
    uint16_t width;
    uint16_t height;
    size_now(c, &width, &height);
    if (w->x1 > w->x2 || w->y1 > w->y2 || w->x2 >= width || w->y2 >= height) {
        return false;
    }
    const uint32_t bytes = (uint32_t)(w->x2 - w->x1 + 1) * (uint32_t)(w->y2 - w->y1 + 1) * 2u;
    return a->len == bytes && a->len <= LCD_FLUSH_MAX;
}

/**
 * @brief Offset of the glass in the panel RAM: as in cfg for 0, counted from the far edge for 180, with the axes
 * swapped for 90 and 270.
 * @param c          Driver context
 * @param[out] ox    X offset in panel RAM
 * @param[out] oy    Y offset in panel RAM
 */
static void ram_offset(const lcd_t *c, uint16_t *ox, uint16_t *oy)
{
    const display_cfg_t *g = &c->cfg;
    switch (c->orientation) {
    case SYS_DISPLAY_ORIENTATION_180:
        *ox = (uint16_t)(c->panel->ram_w - g->offset_x - g->width);
        *oy = (uint16_t)(c->panel->ram_h - g->offset_y - g->height);
        break;
    case SYS_DISPLAY_ORIENTATION_90:
    case SYS_DISPLAY_ORIENTATION_270:
        *ox = g->offset_y;
        *oy = g->offset_x;
        break;
    default:
        *ox = g->offset_x;
        *oy = g->offset_y;
        break;
    }
}

/**
 * @brief Sends CASET or RASET: the start and the end, big endian.
 * @param c    Driver context
 * @param op   CMD_CASET or CMD_RASET
 * @param from Start coordinate
 * @param to   End coordinate
 * @return NULL on success, else the bus error
 */
static err_h set_range(lcd_t *c, uint8_t op, uint16_t from, uint16_t to)
{
    const uint8_t data[4] = {(uint8_t)(from >> 8), (uint8_t)from, (uint8_t)(to >> 8), (uint8_t)to};
    return cmd(c, op, data, sizeof(data));
}

/**
 * @brief End of a transfer, in the ISR: ends the FLUSH and calls the user's done. After RESET (busy already clear)
 * it does nothing. Busy is cleared by one party only, the ISR or RESET (atomic exchange), so a done does not come
 * after RESET from the other core.
 * Limitation: a stale done arriving after RESET and a new FLUSH would finish that new FLUSH (no generation counter).
 * @param ctx Driver context (lcd_t *)
 */
static void flush_done_isr(void *ctx)
{
    lcd_t *c = ctx;
    const display_flush_done_f done = c->flush_done;  // read before clearing busy: a new FLUSH can overwrite them
    void *done_ctx = c->flush_ctx;
    if (__atomic_exchange_n(&c->busy, 0u, __ATOMIC_ACQ_REL) == 0u) {
        return;
    }
    done(done_ctx);
}

/**
 * @brief FLUSH write: the window in panel RAM (CASET, RASET, RAMWR) and one transfer with the pixels. Returns once
 * the transfer is queued; `done` is called from the ISR when it ends.
 * @param c    Driver context
 * @param args Window, pixel buffer, length, done callback and its context
 * @param[out] out Unused
 * @return NULL when queued, else ERR_BAD_ARG, ERR_DISPLAY_BAD_WINDOW, ERR_DISPLAY_FLUSH_BUSY or a bus error
 */
OP_DECLARE_WRITE(CONTRACT_DISPLAY, OP_FLUSH)
{
    (void)out;
    ERR_CHECK(args->pixels != NULL && args->done != NULL, ERR_BAD_ARG);
    const display_window_t *w = &args->window;
    if (!window_ok(c, args)) {
        return ERR_NEW(ERR_DISPLAY_BAD_WINDOW, .id = c->id, .x1 = w->x1, .y1 = w->y1, .x2 = w->x2,
                       .y2 = w->y2);
    }
    if (__atomic_load_n(&c->busy, __ATOMIC_ACQUIRE)) {
        return ERR_NEW(ERR_DISPLAY_FLUSH_BUSY, .id = c->id);
    }
    uint16_t ox;
    uint16_t oy;
    ram_offset(c, &ox, &oy);
    const uint16_t x1 = (uint16_t)(ox + w->x1);
    const uint16_t x2 = (uint16_t)(ox + w->x2);
    const uint16_t y1 = (uint16_t)(oy + w->y1);
    const uint16_t y2 = (uint16_t)(oy + w->y2);
    const bool need_caset = !c->caset_valid || c->last_x1 != x1 || c->last_x2 != x2;
    const bool need_raset = !c->raset_valid || c->last_y1 != y1 || c->last_y2 != y2;

    if (c->dc_fast.set_low != NULL) {
        /* Queued batch: CASET (if changed) + RASET (if changed) + RAMWR + pixels in one bus call, with DC driven
         * by the fast IO callbacks in pre_isr. */
        static const uint8_t k_op_caset = CMD_CASET;
        static const uint8_t k_op_raset = CMD_RASET;
        static const uint8_t k_op_ramwr = CMD_RAMWR;
        const uint8_t caset_data[4] = {(uint8_t)(x1 >> 8), (uint8_t)x1, (uint8_t)(x2 >> 8), (uint8_t)x2};
        const uint8_t raset_data[4] = {(uint8_t)(y1 >> 8), (uint8_t)y1, (uint8_t)(y2 >> 8), (uint8_t)y2};
        spi_xfer_t batch[FLUSH_BATCH_DEPTH];
        uint8_t n = 0;
        if (need_caset) {
            batch[n++] = (spi_xfer_t){
                .tx = &k_op_caset, .tx_len = 1, .pre = c->dc_fast.set_low, .pre_ctx = c->dc_fast.ctx};
            batch[n++] = (spi_xfer_t){
                .tx = caset_data, .tx_len = 4, .pre = c->dc_fast.set_high, .pre_ctx = c->dc_fast.ctx};
        }
        if (need_raset) {
            batch[n++] = (spi_xfer_t){
                .tx = &k_op_raset, .tx_len = 1, .pre = c->dc_fast.set_low, .pre_ctx = c->dc_fast.ctx};
            batch[n++] = (spi_xfer_t){
                .tx = raset_data, .tx_len = 4, .pre = c->dc_fast.set_high, .pre_ctx = c->dc_fast.ctx};
        }
        batch[n++] = (spi_xfer_t){
            .tx = &k_op_ramwr, .tx_len = 1, .pre = c->dc_fast.set_low, .pre_ctx = c->dc_fast.ctx};
        batch[n++] = (spi_xfer_t){.tx = args->pixels,
                                  .tx_len = args->len,
                                  .pre = c->dc_fast.set_high,
                                  .pre_ctx = c->dc_fast.ctx,
                                  .done = flush_done_isr,
                                  .ctx = c};

        c->flush_done = args->done;
        c->flush_ctx = args->done_ctx;
        __atomic_store_n(&c->busy, 1u, __ATOMIC_RELEASE);
        err_h e = sys_spi_queue_batch(&c->spi, batch, n);
        if (e != NULL) {
            __atomic_store_n(&c->busy, 0u, __ATOMIC_RELAXED);
            c->caset_valid = false;
            c->raset_valid = false;
            return e;
        }
        if (need_caset) {
            c->last_x1 = x1;
            c->last_x2 = x2;
            c->caset_valid = true;
        }
        if (need_raset) {
            c->last_y1 = y1;
            c->last_y2 = y2;
            c->raset_valid = true;
        }
        return NULL;
    }

    if (need_caset) {
        ERR_TRY(set_range(c, CMD_CASET, x1, x2));
        c->last_x1 = x1;
        c->last_x2 = x2;
        c->caset_valid = true;
    }
    if (need_raset) {
        ERR_TRY(set_range(c, CMD_RASET, y1, y2));
        c->last_y1 = y1;
        c->last_y2 = y2;
        c->raset_valid = true;
    }
    ERR_TRY(cmd(c, CMD_RAMWR, NULL, 0));
    c->flush_done = args->done;
    c->flush_ctx = args->done_ctx;
    __atomic_store_n(&c->busy, 1u, __ATOMIC_RELEASE);  // after done and ctx: the ISR reads them
    const spi_xfer_t xfer = {
        .tx = args->pixels, .tx_len = args->len, .done = flush_done_isr, .ctx = c};
    err_h e = sys_spi_queue(&c->spi, &xfer);
    if (e != NULL) {
        __atomic_store_n(&c->busy, 0u, __ATOMIC_RELAXED);
    }
    return e;
}

/** @brief Op table of the device: one row per op, with its read and/or write handler. */
static const sys_device_op_t k_ops[] = {
    OP_ENTRY_W(CONTRACT_SYS_DEVICE, OP_RESET), OP_ENTRY_R(CONTRACT_DISPLAY, OP_GEOMETRY),
    OP_ENTRY(CONTRACT_DISPLAY, OP_BACKLIGHT),  OP_ENTRY(CONTRACT_DISPLAY, OP_ORIENTATION),
    OP_ENTRY_R(CONTRACT_DISPLAY, OP_HEALTH),   OP_ENTRY_W(CONTRACT_DISPLAY, OP_FLUSH),
};

SYS_DEVICE_TYPE_DEFINE(DEVICE_SPI_LCD, display_cfg_t, create, suspend, resume, k_ops)
