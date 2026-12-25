/**
 * @file sim_lcd.c
 * @brief The panel of an SPI display (ILI9341, ST7789): it takes the driver's commands as the chip does, keeps the picture
 * in its RAM and shows the part behind the glass, as the user sees it in the orientation set.
 *
 * The bytes come in the interrupt at the end of a transfer (sim_spi.c). The simulation's task takes a picture over between two
 * of LVGL's, and sends the rows that are other than before.
 * The module is taken to be as its device's settings say: its mirroring, colour order and inversion are not seen here.
 */
#include <string.h>

#include "sim.h"
#include "sys_display_contract/sys_display_contract.h"
#include "utils.h"

#define SPI_LCD_TYPE 0x0050u
#define LCDS         2u
#define RAM_W        240u  // both controllers', in orientation 0
#define RAM_H        320u
#define RUN_MAX      255u
#define DRAWING_WAIT_MS 10u  // for LVGL to end its picture; the next step waits again

/* MIPI DCS commands */
#define SWRESET 0x01u
#define SLPIN   0x10u
#define SLPOUT  0x11u
#define DISPOFF 0x28u
#define DISPON  0x29u
#define CASET   0x2Au
#define RASET   0x2Bu
#define RAMWR   0x2Cu
#define MADCTL  0x36u

#define MADCTL_MY 0x80u
#define MADCTL_MX 0x40u
#define MADCTL_MV 0x20u

/* Read power mode: the booster on, awake, normal mode, display on */
#define POWER_BOOSTER 0x80u
#define POWER_AWAKE   0x10u
#define POWER_NORMAL  0x08u
#define POWER_ON      0x04u

/** @brief A window of the RAM, or the glass over it: the first column and row and the size, as MADCTL turns them. */
typedef struct {
  uint16_t x;
  uint16_t y;
  uint16_t w;
  uint16_t h;
} area_t;

struct sim_lcd_s {
  volatile bool used;
  display_cfg_t cfg;
  sim_ctl_t* picture;
  const sim_ctl_t* dc;
  const sim_ctl_t* backlight;  // NULL: always on
  uint8_t upright;             // MADCTL of orientation 0 on this module
  volatile uint8_t turn;       // MADCTL's MX, MY and MV against `upright`
  volatile bool awake;
  volatile bool on;
  volatile bool drawn;         // something came since the picture was taken over
  uint8_t shown_turn;          // `turn` of the picture taken over
  bool all;                    // every row is due on the line, also one that did not change
  uint8_t op;                  // the command whose data comes
  uint8_t arg[4];
  uint8_t args;
  uint16_t x1, x2, y1, y2;     // the window
  uint16_t x, y;               // where the next pixel goes
  uint8_t high;                // the first byte of a pixel cut by the end of a transfer
  bool half;
  volatile bool changed[RAM_H];  // rows of the glass drawn since then
};

static sim_lcd_t s_lcd[LCDS];
U_PSRAM_BSS static uint16_t s_ram[LCDS][RAM_H][RAM_W];    // in orientation 0, however the picture is turned
U_PSRAM_BSS static uint16_t s_shown[LCDS][RAM_H * RAM_W];  // the picture taken over: the glass's rows, as the user has them
U_MUTEX_DEFINE(sim_drawing);                               // LVGL draws, or the picture is taken over

uint32_t __real_lv_timer_handler(void);

/** @brief The glass in the columns and rows of the present turn. */
static area_t glass(const sim_lcd_t* l, uint8_t turn) {
  const uint16_t x = turn & MADCTL_MX ? (uint16_t)(RAM_W - l->cfg.offset_x - l->cfg.width) : l->cfg.offset_x;
  const uint16_t y = turn & MADCTL_MY ? (uint16_t)(RAM_H - l->cfg.offset_y - l->cfg.height) : l->cfg.offset_y;
  return turn & MADCTL_MV ? (area_t){.x = y, .y = x, .w = l->cfg.height, .h = l->cfg.width}
                          : (area_t){.x = x, .y = y, .w = l->cfg.width, .h = l->cfg.height};
}

/** @brief The place in the RAM of a column and a row, NULL outside of it. */
static uint16_t* pixel(const sim_lcd_t* l, uint8_t turn, uint32_t column, uint32_t row) {
  uint32_t x = turn & MADCTL_MV ? row : column;
  uint32_t y = turn & MADCTL_MV ? column : row;
  if (x >= RAM_W || y >= RAM_H) {
    return NULL;
  }
  x = turn & MADCTL_MX ? RAM_W - 1u - x : x;
  y = turn & MADCTL_MY ? RAM_H - 1u - y : y;
  return &s_ram[l - s_lcd][y][x];
}

/** @brief From one pixel of a row to the next, in the RAM. */
static ptrdiff_t step_of(uint8_t turn) {
  const bool down = (turn & MADCTL_MV) != 0;  // the picture's row runs along the RAM's column
  return (down ? (ptrdiff_t)RAM_W : 1) * (turn & (down ? MADCTL_MY : MADCTL_MX) ? -1 : 1);
}

/* ---- What comes on the bus: in an interrupt, or in the driver's task while nothing is queued ---- */

static void take_command(sim_lcd_t* l, uint8_t op) {
  l->op = op;
  l->args = 0;
  switch (op) {
    case SWRESET:
      l->awake = false;
      l->on = false;
      break;
    case SLPIN:
    case SLPOUT:
      l->awake = op == SLPOUT;
      break;
    case DISPOFF:
    case DISPON:
      l->on = op == DISPON;
      break;
    case RAMWR:
      l->x = l->x1;
      l->y = l->y1;
      l->half = false;
      break;
    default:
      break;
  }
}

/** @brief The data of a command that sets something the picture depends on. */
static void take_argument(sim_lcd_t* l, uint8_t value) {
  if (l->args == sizeof(l->arg)) {
    return;
  }
  l->arg[l->args++] = value;
  if (l->op == MADCTL && l->args == 1) {
    const uint8_t turn = (value ^ l->upright) & (MADCTL_MX | MADCTL_MY | MADCTL_MV);
    if (turn != l->turn) {
      l->turn = turn;
      l->drawn = true;
    }
  } else if ((l->op == CASET || l->op == RASET) && l->args == 4) {
    const uint16_t from = (uint16_t)(l->arg[0] << 8 | l->arg[1]);
    const uint16_t to = (uint16_t)(l->arg[2] << 8 | l->arg[3]);
    *(l->op == CASET ? &l->x1 : &l->y1) = from;
    *(l->op == CASET ? &l->x2 : &l->y2) = to;
  }
}

/** @brief `count` pixels, high byte first, from the place of the next one on: not past the end of the window's row. */
static void put_piece(sim_lcd_t* l, uint8_t turn, const uint8_t* data, size_t count) {
  uint16_t* at = pixel(l, turn, l->x, l->y);
  if (at != NULL) {
    const ptrdiff_t step = step_of(turn);
    const size_t room = (turn & MADCTL_MV ? RAM_H : RAM_W) - l->x;
    for (size_t i = 0; i < count && i < room; i++) {
      at[(ptrdiff_t)i * step] = (uint16_t)(data[2u * i] << 8 | data[2u * i + 1u]);
    }
  }
}

/** @brief Whole pixels along the window's rows. */
static void put_pixels(sim_lcd_t* l, const uint8_t* data, size_t count) {
  const uint8_t turn = l->turn;
  const area_t g = glass(l, turn);
  while (count > 0) {
    const size_t left = l->x < l->x2 ? (size_t)(l->x2 - l->x) + 1u : 1u;  // in the row
    const size_t n = count < left ? count : left;
    put_piece(l, turn, data, n);
    if (l->y >= g.y && l->y < g.y + g.h) {
      __atomic_store_n(&l->changed[l->y - g.y], true, __ATOMIC_RELEASE);
    }
    if (n == left) {
      l->x = l->x1;
      l->y = l->y >= l->y2 ? l->y1 : (uint16_t)(l->y + 1u);
    } else {
      l->x = (uint16_t)(l->x + n);
    }
    data += 2u * n;
    count -= n;
  }
  l->drawn = true;
}

/** @brief Pixels, which the end of a transfer may cut in half. */
static void take_pixels(sim_lcd_t* l, const uint8_t* data, size_t len) {
  if (l->half && len > 0) {
    const uint8_t cut[2] = {l->high, data[0]};
    l->half = false;
    put_pixels(l, cut, 1);
    data++;
    len--;
  }
  put_pixels(l, data, len / 2u);
  if (len % 2u != 0) {
    l->high = data[len - 1u];
    l->half = true;
  }
}

void sim_lcd_take(sim_lcd_t* l, const uint8_t* data, size_t len) {
  if (l->dc->value == 0) {
    take_command(l, data[0]);  // what follows it is clocked out for the answer
  } else if (l->op == RAMWR) {
    take_pixels(l, data, len);
  } else {
    for (size_t i = 0; i < len; i++) {
      take_argument(l, data[i]);
    }
  }
}

uint8_t sim_lcd_power_mode(const sim_lcd_t* l) {
  return (uint8_t)(POWER_NORMAL | (l->awake ? POWER_BOOSTER | POWER_AWAKE : 0u) | (l->on ? POWER_ON : 0u));
}

/* ---- The display's device ---- */

sim_lcd_t* sim_lcd_attach(int cs) {
  static const sim_desc_t k_picture = {SIM_DISPLAY, "%", 10, 0, 1000, 0};
  for (uint8_t id = 0; id < SYS_DEVICE_COUNT; id++) {
    if (sim_device_type(id) != SPI_LCD_TYPE) {
      continue;
    }
    display_cfg_t cfg;
    memcpy(&cfg, sim_device_cfg(id), sizeof(cfg));
    if ((sys_io_pin_valid(cfg.cs) ? (int)cfg.cs.pin : -1) != cs) {
      continue;
    }
    for (size_t i = 0; i < LCDS; i++) {
      sim_lcd_t* l = &s_lcd[i];
      if (l->used) {
        continue;
      }
      memset(l, 0, sizeof(*l));
      memset(s_ram[i], 0, sizeof(s_ram[i]));
      l->cfg = cfg;
      l->upright = (uint8_t)((cfg.panel == SYS_DISPLAY_PANEL_ILI9341 ? MADCTL_MX : 0u) ^
                             (cfg.flags & SYS_DISPLAY_FLAG_MIRROR_X ? MADCTL_MX : 0u) ^
                             (cfg.flags & SYS_DISPLAY_FLAG_MIRROR_Y ? MADCTL_MY : 0u));
      l->dc = sim_pin_row(cfg.dc, "level");
      l->backlight = sys_io_pin_valid(cfg.backlight) ? sim_pin_row(cfg.backlight, "duty") : NULL;
      l->picture = sim_ctl(id, "picture", "Picture", &k_picture, NULL, l);
      l->used = true;
      return l;
    }
  }
  return NULL;
}

void sim_lcd_detach(sim_lcd_t* l) {
  sim_lock();
  l->used = false;
  sim_ctl_hide(l->picture);
  sim_unlock();
}

/* ---- The line ---- */

void sim_lcd_told(const sim_ctl_t* ctl, uint16_t* width, uint16_t* height) {
  sim_lcd_t* l = ctl->ctx;
  const area_t g = glass(l, l->shown_turn);
  *width = g.w;
  *height = g.h;
  for (size_t row = 0; row < RAM_H; row++) {
    l->changed[row] = true;
  }
  l->all = true;
  l->drawn = true;
}

/** @brief How bright the picture is, in 1/1000: 0 while the panel is off or asleep. */
static int32_t brightness(const sim_lcd_t* l) {
  if (!l->awake || !l->on) {
    return 0;
  }
  if (l->backlight == NULL) {
    return 1000;
  }
  return l->cfg.flags & SYS_DISPLAY_FLAG_BL_ACTIVE_LOW ? 1000 - l->backlight->value : l->backlight->value;
}

/** @brief Takes over a row of the glass, which the driver has checked to lie in the RAM; whether it is another than the user has. */
static bool take_over_row(sim_lcd_t* l, const area_t* g, uint16_t row) {
  const uint16_t* from = pixel(l, l->shown_turn, g->x, (uint32_t)g->y + row);
  const ptrdiff_t step = step_of(l->shown_turn);
  uint16_t* to = &s_shown[l - s_lcd][(size_t)row * g->w];
  bool other = false;
  for (size_t x = 0; x < g->w; x++) {
    const uint16_t colour = from[(ptrdiff_t)x * step];
    other = other || to[x] != colour;
    to[x] = colour;
  }
  return other;
}

/** @brief Takes over what was drawn since the last time and marks the rows to send; whether there is one. */
static bool take_over(sim_lcd_t* l, bool* due) {
  if (l->turn != l->shown_turn) {
    l->shown_turn = l->turn;
    l->picture->tell = true;  // its new size first, then all of it
    return false;
  }
  const area_t g = glass(l, l->shown_turn);
  bool any = false;
  l->drawn = false;  // before the rows: one drawn from now on is for the next time
  for (uint16_t row = 0; row < g.h; row++) {
    const bool changed = __atomic_exchange_n(&l->changed[row], false, __ATOMIC_ACQ_REL);
    due[row] = (changed && take_over_row(l, &g, row)) || l->all;
    any = any || due[row];
  }
  l->all = false;
  return any;
}

/** @brief Sends one row of the picture taken over as runs of one colour. */
static void send_row(const sim_lcd_t* l, uint16_t width, uint16_t row) {
  static uint8_t runs[RAM_H * 3u];  // the simulation's task only
  const uint16_t* at = &s_shown[l - s_lcd][(size_t)row * width];
  size_t n = 0;
  for (size_t x = 0; x < width;) {
    size_t count = 1;
    while (count < RUN_MAX && x + count < width && at[x + count] == at[x]) {
      count++;
    }
    runs[n++] = (uint8_t)count;
    runs[n++] = (uint8_t)(at[x] >> 8);
    runs[n++] = (uint8_t)at[x];
    x += count;
  }
  sim_row_out(l->picture, row, runs, n);
}

/** @brief LVGL's turn: it draws one picture, or nothing. No picture is taken over meanwhile, so the user never sees a half. */
uint32_t __wrap_lv_timer_handler(void) {
  (void)xSemaphoreTake(sim_drawing, portMAX_DELAY);
  const uint32_t next = __real_lv_timer_handler();
  (void)xSemaphoreGive(sim_drawing);
  return next;
}

void sim_lcd_step(void) {
  static bool due[RAM_H];
  for (size_t i = 0; i < LCDS; i++) {
    sim_lcd_t* l = &s_lcd[i];
    if (!l->used) {
      continue;
    }
    sim_ctl_show(l->picture, brightness(l));
    if (l->picture->tell || !l->drawn || xSemaphoreTake(sim_drawing, pdMS_TO_TICKS(DRAWING_WAIT_MS)) != pdTRUE) {
      continue;
    }
    const bool any = sim_interrupts_done() && take_over(l, due);
    (void)xSemaphoreGive(sim_drawing);
    if (any) {
      const area_t g = glass(l, l->shown_turn);
      for (uint16_t row = 0; row < g.h; row++) {
        if (due[row]) {
          send_row(l, g.w, row);
        }
      }
      sim_picture_out(l->picture);
    }
  }
}
