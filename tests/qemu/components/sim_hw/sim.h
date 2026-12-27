/**
 * @file sim.h
 * @brief The simulated hardware under the board's drivers, for the firmware in QEMU (tests/qemu/README.md): private to
 * this component. The firmware's own sources run as they are; the ESP-IDF calls below them end here at link time
 * (`--wrap`, CMakeLists.txt).
 *
 * Everything a user sets or sees is a control: a sensor's voltage, a pin's level, a PWM's duty. A model reads its inputs
 * from its controls and shows its outputs in them. The controls go over a second serial line (sim_controls.c), where the
 * board describes them itself, so the program on the other side knows no chip.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sys_io_contract.h"

/** @brief Longest control ID, with its end: "<device>.<key>". */
#define SIM_ID_MAX   24u
/** @brief Longest control name, with its end. */
#define SIM_NAME_MAX 28u
/** @brief Largest create struct of a device that a model reads (the DRV8962's). */
#define SIM_CFG_MAX  64u

/** @brief What a control is for the user. */
typedef enum {
  SIM_INPUT,   /**< A value the user sets (what a sensor sees) */
  SIM_SWITCH,  /**< An input of 0 or 1 */
  SIM_OUTPUT,  /**< A value the board drives */
  SIM_SERIAL,  /**< A serial line: bytes both ways, no value */
  SIM_DISPLAY, /**< A display's picture, sent by rows; its value is its brightness */
} sim_kind_e;

/** @brief How a control is described to the user. */
typedef struct {
  sim_kind_e kind;
  const char* unit;  /**< Of value / scale; "" for none */
  int32_t scale;     /**< The value is in 1/scale of the unit */
  int32_t min;
  int32_t max;
  int32_t def;       /**< The value until something sets it */
} sim_desc_t;

typedef struct sim_ctl_s sim_ctl_t;

/** @brief The model's reaction to a new input value. Runs under the lock of the simulation, on any task. */
typedef void (*sim_changed_f)(void* ctx, sim_ctl_t* ctl);

/** @brief One control. Its place in the table never changes, so a model keeps a pointer to it. */
struct sim_ctl_s {
  char id[SIM_ID_MAX];      /**< "" for a free row */
  char name[SIM_NAME_MAX];
  const sim_desc_t* desc;   /**< NULL until a model shows it: the value was set before the device exists */
  uint8_t device;
  bool live;                /**< A device has it now */
  bool set;                 /**< The value came from the user or from another chip, not from `def` */
  bool driven;              /**< Another chip drives it (an alert line): not the user's to set */
  volatile bool tell;       /**< Its description is due on the line */
  volatile bool changed;    /**< Its value is due on the line */
  volatile int32_t value;
  sim_changed_f on_change;
  void* ctx;
};

/* ---- Controls (sim_controls.c) ---- */

/** @brief Takes the lock of the simulation (recursive). Never from an interrupt. Nothing of the firmware is called under it. */
void sim_lock(void);
/** @brief Gives the lock of the simulation back. */
void sim_unlock(void);

/**
 * @brief Shows a control of a device, with the value it had last (a removed device's values are kept), else the default.
 * @param device    The device's ID
 * @param key       Its key in the device, "voltage_1"
 * @param name      Its name for the user
 * @param desc      How it is described; stays valid (static)
 * @param on_change Called when an input gets a value, or NULL
 * @param ctx       Passed to `on_change`
 * @return The control; never NULL
 */
sim_ctl_t* sim_ctl(uint8_t device, const char* key, const char* name, const sim_desc_t* desc, sim_changed_f on_change,
                   void* ctx);

/** @brief sim_ctl for the n-th of the same: the key "<key>_<n>" and the name "<name> <n>". */
sim_ctl_t* sim_ctl_n(uint8_t device, const char* key, const char* name, unsigned n, const sim_desc_t* desc,
                     sim_changed_f on_change, void* ctx);

/** @brief Takes a control away from the user; its value is kept. NULL is fine. */
void sim_ctl_hide(sim_ctl_t* ctl);

/** @brief sim_ctl_hide of every control of a device. */
void sim_ctl_hide_device(uint8_t device);

/** @brief Shows an output's value. From any task or interrupt, without the lock. */
void sim_ctl_show(sim_ctl_t* ctl, int32_t value);

/** @brief Sends the bytes a serial line of the board put out to the user. */
void sim_serial_out(const sim_ctl_t* ctl, const uint8_t* data, size_t len);

/** @brief Sends a row of a display's next picture: runs of one colour, 3 bytes each (how many pixels, RGB565 high byte first). */
void sim_row_out(const sim_ctl_t* ctl, uint16_t row, const uint8_t* runs, size_t len);

/** @brief The rows sent since the last call are a whole picture: the user sees it now. */
void sim_picture_out(const sim_ctl_t* ctl);

/** @brief Runs `fn(arg)` soon in an interrupt, as the hardware's own interrupt would. From a task. */
void sim_interrupt(void (*fn)(void*), void* arg);

/** @brief Whether every one asked for has run. From the simulation's task. */
bool sim_interrupts_done(void);

/* ---- Devices and pins (sim_devices.c) ---- */

/** @brief The type of device `id`, from its CREATE on; 0 when it does not exist. */
uint16_t sim_device_type(uint8_t id);

/** @brief The create struct of device `id` (SIM_CFG_MAX bytes, zeros after its end). */
const uint8_t* sim_device_cfg(uint8_t id);

/** @brief A pin at an offset of a create struct. */
sys_io_pin_t sim_cfg_pin(const uint8_t* cfg, size_t at);

/** @brief The control of a pin's level, or of an analog pin's voltage in mV, whichever device the pin is on. */
sim_ctl_t* sim_pin(sys_io_pin_t pin, bool analog, const char* name, const sim_desc_t* desc, sim_changed_f on_change,
                   void* ctx);

/** @brief The control of a pin that another device sets up, by its key there ("level", "duty"): its value is what the pin does,
 * the default until it is set up. The pin is valid. */
sim_ctl_t* sim_pin_row(sys_io_pin_t pin, const char* key);

/** @brief A chip drives another device's pin: its level, or its voltage in mV. SYS_IO_PIN_NONE is fine. */
void sim_pin_drive(sys_io_pin_t pin, bool analog, int32_t value);

/** @brief The chip that drove the pin is gone: the pin is the user's again. */
void sim_pin_release(sys_io_pin_t pin, bool analog);

/** @brief Descriptions that several models use. */
extern const sim_desc_t sim_level_in, sim_level_in_high, sim_level_out, sim_switch, sim_duty, sim_frequency;

/* ---- The panel of an SPI display (sim_lcd.c), for the bus it is on (sim_spi.c) ---- */

typedef struct sim_lcd_s sim_lcd_t;

/** @brief The display whose chip select is this pin of the ESP (-1: none), as it attaches to its bus. NULL: no display. */
sim_lcd_t* sim_lcd_attach(int cs);

/** @brief The display leaves its bus. */
void sim_lcd_detach(sim_lcd_t* l);

/** @brief Bytes of one transfer, at least one, with the level its data/command pin has now. Also from an interrupt. */
void sim_lcd_take(sim_lcd_t* l, const uint8_t* data, size_t len);

/** @brief What the panel answers to "read power mode". */
uint8_t sim_lcd_power_mode(const sim_lcd_t* l);

/* ---- The parts called by sim_devices.c and sim_controls.c ---- */

/** @brief A display's control is being described: the size of its picture now. Every row is due after it. */
void sim_lcd_told(const sim_ctl_t* ctl, uint16_t* width, uint16_t* height);

/** @brief sim_lcd_told for the LEDs of a strip; false when the control is not a strip's. */
bool sim_leds_told(const sim_ctl_t* ctl, uint16_t* width, uint16_t* height);

/** @brief The LED strips that changed, a row each. The simulation's task, without its lock. */
void sim_leds_step(void);

/** @brief The rows of the displays that changed, as many as fit in a step. The simulation's task, without its lock. */
void sim_lcd_step(void);

/** @brief Device `id` is being made: a part on pins is on the board now; one on a bus comes when its driver probes. */
void sim_part_place(uint8_t id);

/** @brief The board gave a pulse on a pin of the ESP: the part on it hears it. Its level when the board looks. */
bool sim_part_pulse(sys_io_pin_t pin, const io_pulse_args_t* p);

/** @brief Device `id` is gone: its chips let go of their controls and lines. */
void sim_i2c_device_gone(uint8_t id);

/** @brief One step of what the chips do by themselves (a conversion). Every tick of the simulation, under its lock. */
void sim_i2c_step(void);

/** @brief The bytes of the UART ports to the user. */
void sim_uart_step(void);

/** @brief Bytes from the user to the serial line with this control ID; without one they are lost, as on a loose wire. */
void sim_uart_in(const char* id, const uint8_t* data, size_t len);
