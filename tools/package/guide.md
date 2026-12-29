# runIT packages: how to write one

A package adds a device to a runIT board (ESP32-S3) and to the app, with no change in either: a driver in C, and beside it what the
app shows. This file is all there is to know. The first part says how each piece is written, the second is a whole package, the third
lists every function, type and field.

## In five minutes

```sh
python package.py new device anna/bme280   # a folder with a working LM75 driver under your name
python package.py build bme280             # makes bme280/anna-bme280-1.0.0.runitpkg, or says what is wrong
```

Then change it into yours, one file at a time, and build after each. The build compiles with every warning on, compares the driver
with its descriptor, checks every file, and says what to do in words. In the app the file goes in with Library > Add from file. On the
simulated board a package can be tried before the hardware is on the desk.

## The folder

| File | What it is | Needed |
|---|---|---|
| `runit-package.json` | Name `author/name`, version, license, one sentence, search words, the address of its repository (`url`) | yes |
| `device_<id>.c` | The driver | yes |
| `device_<id>.json` | Its descriptor: settings with their limits, commands, events, supply pins. The app makes its forms from it | yes |
| `block_<id>.json` | The block for programs. Only data: the board runs every such block with one engine | no |
| `part_<id>.json` | The drawing on the canvas, with its pins | no |
| `sim_<id>.c`, `sim_<id>.json` | The chip on the simulated board, and how the app shows its controls | no |
| `guide.html`, pictures | The page a user reads: wiring, first steps, trouble | no |

`<id>` is the device's `id`, in lower case. A package may hold several device types, each with its own files; the drivers may share a
header. Everything in the folder goes into the file, the sources too.

**Numbers that stay.** The type's number comes from author and id: `new` writes it, `build` checks it, projects store it. So neither
is ever renamed. The settings' struct is stored too: another layout is a new major version.

## The driver

`#include "runit_package.h"` and nothing else. The order is always the same:

1. `SYS_DEVICE_TYPE_DECLARE(NAME, 0x....)`: the type.
2. `OWN_NAME_OPERATIONS`: its commands, one row each: `X(P, OP_NAME, number, key, value, flags)`. A read takes the key and answers
   the value, a write takes the value; `cmd_none_t` is nothing. Then `SYS_DEVICE_OWN_DECLARE(OWN_NAME)`.
3. `NAME_EVENTS`: what it tells by itself. Then `SYS_DEVICE_OWN_EVENTS(NAME)`.
4. The settings, a packed struct, byte for byte as `config.fields` of the descriptor.
5. The device, a struct with everything it remembers. `#define SYS_DEVICE_CTX that_struct`.
6. The handlers: `OP_DECLARE_READ(OWN_NAME, OP_X) { ... }`, `OP_DECLARE_WRITE(...)`. Inside, `c` is the device and `args` the key or
   the value. A read fills `*value` (`value->field` of a struct) and returns `NULL`. One whose answer is not one value (rows, data)
   writes `out` itself: `OP_DECLARE_READ_OUT(...)`.
7. `suspend` (the safe state: outputs off), `resume` (back to work), `create` (checks the settings, takes what it needs).
8. `k_ops`, the table of the handlers, and `SYS_DEVICE_TYPE_DEFINE(NAME, cfg_t, create, suspend, resume, k_ops)`.

### Rules

- **No static variables.** Two devices of one type would share them, and a package has no memory for them. Everything is in the
  device's struct, which starts zeroed. `static const` tables are fine.
- **Everything taken is given back by the board**: a bus address, a pin, a timer, a subscription. There is no "remove" to write. For
  something else (a buffer) add a resource before it is taken: `sys_device_res_add`.
- **Every error is returned**, never swallowed: `ERR_TRY(call)`, `ERR_CHECK(condition, ERR_BAD_ARG)`,
  `ERR_CHECK_RANGE(value, from, to)`. In a place with no caller: `err_report(error)`. Raise the errors that are there; a package has
  no own codes.
- **Hardware only through the contracts**: no FreeRTOS, ESP-IDF or registers of the ESP32.
- **Handlers are short.** They run under the device's lock, so its fields need no protection, and nobody else gets the device
  meanwhile. Longer than some 10 ms: start it, and look at the result in a timer's step. `board_time_delay_us` is for microseconds a
  chip needs.
- **Values are integers with a unit in the name**: `mV`, `mA`, `mC`, `Pa`. The app scales them for the user.
- **Check the chip** in `create`: read its ID register and return `ERR_NEW(ERR_SENSOR_WRONG_CHIP, .id = id, .got = chip, .want = CHIP_ID)` when it is another. The user then sees at once that
  the wiring or the address is wrong.
- Figures and registers come from the datasheet, never from memory. Name its sections in the comment on top.

### Recipes

A chip on I2C. In `create`:

```c
ERR_TRY(sys_i2c_dev_attach(id, &c->i2c, cfg->i2c_bus, cfg->i2c_addr, 400000));   // sys_i2c_dev_t i2c in the struct
```

Then anywhere: `sys_i2c_reg_read`, `sys_i2c_reg_write`, `sys_i2c_reg_read_u16(&c->i2c, reg, &value, SYS_I2C_BE)`,
`sys_i2c_reg_update(&c->i2c, reg, mask, bits)`, `sys_i2c_write_read` for anything else.

A chip on SPI, its CS a pin of the ESP32:

```c
ERR_TRY(sys_io_claim_peripheral(id, &c->cs, cfg->cs));                             // sys_io_claim_t cs
const spi_attach_args_t spi = {.cs = cfg->cs.pin, .queue_depth = 1, .clock_Hz = 1000000};
ERR_TRY(sys_spi_dev_attach(id, &c->spi, cfg->spi_bus, &spi));                      // sys_spi_dev_t spi
ERR_TRY(sys_spi_transfer(&c->spi, tx, rx, sizeof(tx)));
```

A sensor on a serial line, each message to an op of its own:

```c
X(P, OP_RX, 0x02, cmd_none_t, sys_uart_rx_t, SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)
ERR_TRY(sys_uart_port_subscribe(id, &c->port, cfg->uart, OWN_NAME_OP_RX));         // sys_uart_port_t port
OP_DECLARE_WRITE_TAIL(OWN_NAME, OP_RX) { /* tail, tail_len: the message */ return NULL; }
```

Pins, of the ESP32 or of an expander alike (`sys_io_pin_t` in the settings):

```c
ERR_TRY(sys_io_claim_output(id, &c->reset, cfg->reset_pin, true));                 // sys_io_claim_t reset
ERR_TRY(sys_io_claim_drive(&c->reset, false));
ERR_TRY(sys_io_claim(id, &c->pwm, cfg->pwm_pin, SYS_IO_MODE_PWM, 0, 0));
ERR_TRY(SYS_IO_WRITE(cfg->pwm_pin, OP_PWM_DUTY, .duty = 2048));                    // of 4095
ERR_TRY(sys_io_claim(id, &c->in, cfg->sensor_pin, SYS_IO_MODE_ADC, 0, 0));
ERR_TRY(sys_io_get_voltage(cfg->sensor_pin, &mV));
```

An alert line: its falling edge runs an op, also while the device is suspended (so the line is let go):

```c
X(P, OP_ALERT, 0x03, cmd_none_t, sys_event_t, SYS_DEVICE_OP_LOCAL | SYS_DEVICE_OP_ALWAYS | SYS_DEVICE_OP_TAIL)
ERR_TRY(sys_io_claim_input(id, &c->alert, cfg->alert_pin, IO_EV_FALLING, OWN_NAME_OP_ALERT, SYS_IO_INTR_MODE_FALLING_EDGE));
OP_DECLARE_EVENT(OWN_NAME, OP_ALERT) { /* read the chip's status */ return NULL; }
```

An optional pin is `SYS_IO_PIN_NONE` when the user leaves it out: each of these calls then does nothing. Test with `sys_io_pin_valid`.

Something every so often: `sys_device_timer_init(id, &c->timer, OWN_NAME_OP_TICK)` and `sys_device_timer_start(&c->timer, ms)` in
`create`, an op with `SYS_DEVICE_OP_LOCAL` as its step. A step is left out while the device is suspended or busy.

A chip on one wire (1-Wire), and any other line whose times count. Exact pulses, edges by the interrupt, never a loop that watches a
pin. They need a pin of the ESP32, not of an expander: `sys_io_claim_timed` says so to the user.

```c
ERR_TRY(sys_io_claim_timed(id, &c->wire, cfg->pin, SYS_IO_MODE_OUTPUT_OPEN_DRAIN_PULLUP, true));  // sys_io_claim_t wire
ERR_TRY(sys_io_claim_pulse(&c->wire, false, 3, 12, &bit));                         // low for 3 us, looked at 12 us after its start
c->edges = (sys_io_edges_t){.us = c->edge_us, .max = 2, .mode = SYS_IO_INTR_MODE_BOTH_EDGES};  // both in the struct
ERR_TRY(sys_io_claim_edges(&c->echo, &c->edges));                                  // a step later: count, edge_us[1] - edge_us[0]
// Bits told by their length: .frame_us = 300, longer than any level of them. Then the hardware times the frame, no interrupt is late.
ERR_TRY(sys_io_onewire_search(&c->wire, c->rom, SENSORS_MAX, &found));             // also _reset, _write, _read, _crc8
```

A frame with a check sum: `crc16_ccitt`, `crc32_ieee`, `sys_io_onewire_crc8`.

A look inside while you write it: `board_log("raw 0x%04X", raw);` comes up in the app's Console. Take it out before others get the
package: what a user has to know is an error or an event.

An event: `return SYS_EVENT_PUBLISH_DEFER(NAME_EV_HOT, c->id, channel, .mC = mC);`

Another device (a regulator, a motor driver): `sys_device_require_op` in `create`, then `SYS_DEVICE_GET` and `SYS_DEVICE_SET`.

### A sensor

Whatever measures something implements `SENSOR`, and nothing more is needed: the app shows its values, the block `Sensor` reads them. Its
channels are in the descriptor, `"provides": { "channels": { "count": 2, "labels": ["Temperature", "Humidity"], "units": ["°C", "%"] } }`,
and a value is in thousandths of the channel's unit. The answer is the last reading, at once: a timer's step measures and keeps it.

```c
sys_sensor_reading_t reading[2];                                                   // in the struct
c->reading[0] = (sys_sensor_reading_t){.value = mC, .state = SYS_SENSOR_OK};       // or .state = SYS_SENSOR_NO_ANSWER, _BAD_DATA, _OUT_OF_RANGE
OP_DECLARE_READ(CONTRACT_SENSOR, OP_VALUE) { return sys_sensor_answer(c->reading, 2, c->id, args->channel, value); }
```

### Being a device of a known kind

A chip that measures current, gives a voltage, has pins or drives a motor implements the contract of its kind: then the app's screens,
the built-in blocks and other drivers know it, and it needs no block. Write the handlers of the contract's ops
(`OP_DECLARE_READ(CONTRACT_PMON, OP_VOLTAGE)`), list them in `k_ops`, name the contract in the descriptor's `contracts`, and what of
it the chip cannot do in `lacks`. Contracts: `SENSOR` (above), `IO` (pins), `HBRIDGE`, `POWER_MONITOR`, `POWER_VREG`, `POWER_SUPPLY`, `POWER_USB_PD`,
`DISPLAY`, `I2C`, `SPI`, `UART`.

## The descriptor

- `config.fields`: one per member of the settings' struct with its `offset`, `raw_type`, `label`, `min`, `max`, `default`. A bus is
  `"type": "device"` with `requires_contract`, a pin is `"type": "pin"` with `requires`. The limits are checked in `create` too: a
  program may send anything.
- `commands`: one per op that is not LOCAL, with the same number and sides. `scale: 1000` on a value in thousandths shows degrees.
- `events`: `id`, `label`, `description`.
- `power_pins`: the supply with its voltages. The canvas warns of a wrong one.
- `electrical.max_current_mA`: the most it draws, from its datasheet. The canvas adds the currents of a supply up; without it, it says the current is not known.

## The block

`"integration": "device"`, `device.device_type` the id of the type, and `variants`: one for each thing a program does, each an `op` of the
descriptor's `commands`. The engine on the board reads or writes it; there is no code. A variant that reads has its values as outputs, one that writes takes its
arguments as inputs and sends them when one changes, or once per enable with `"activation": {"kind": "enable-rising"}`.

- `args.<id>`: `alias`, `unit`, `scale` (percent to the driver's steps), `required`, `input`, `hints`, and `hold`: a value past it is
  held there and not refused.
- `returns.<id>` (`result` for a single value): `alias`, `unit`, `scale`.
- At most 6 inputs and 4 outputs.
- A field `idle` says what happens when the block is switched off: 0 for nothing, or 0xFF00 + the number of a command that writes.

## The drawing

Seen from above, in millimetres, from the top left corner. `pcb` is the board's colour, `drawing` a list from the bottom up:

- pieces that all parts share, by the name `is` and the places `at` (`[x, y]` or `[x, y, degrees]`): `resistor`, `capacitor`, `led`,
  `diode`, `chip` (`legs`, `quad`, `text`), `regulator`, `electrolytic`, `can`, `inductor`, `button`, `jst`, `usb_c`, `usb_micro`,
  `esp_module`, `plate`, `hole`, `screw`, `print` (text, `h` high), `pixel`, `screen`, `cylinder`;
- markup of your own: `g`, `path`, `circle`, `rect`, `line`. No colours: a class is the material, and each theme has its colour. Surfaces: `part-black`,
  `part-dark`, `part-white`, `part-silver`, `part-gold`, `part-yellow`, `part-azure`, `part-glass`. Light: `part-shine`, `part-shade`. Lines: `part-trace`, `part-seam`.

`connectors` are rows of pins: the first at `x`, `y`, each next one `dx`, `dy` on; `side` is where the wires leave. A pin is
`power.VCC` (one of `power_pins`), a setting (`alert_pin`), a line of a bus (`i2c_bus.sda`, `spi_bus.mosi`), `pin.3` (a pin the
device gives to others) or `nc.X` (nothing). `=NAME` after it is what the part has printed there. Take the measures from the
datasheet or a photo with a 2.54 mm header on it, and draw anew: never copy a picture.

## The simulation

`sim_<id>.c` includes `sim_package.h` and is the chip as the driver sees it: its registers, and controls for what a user sets
(a temperature) or sees (an output). `attach` shows the controls when the device is made, `write` and `read` are the bytes on the I2C bus, `step` runs
every 10 ms. A part on pins ends with `SIM_PIN_MODEL_DEFINE` instead: `pulse` is what the board did on its wire, and `sim_pin_edges` the answer. What it remembers is in `c`. `sim_<id>.json` puts the controls into groups for the app.
Write only what the driver uses. A device that works through the pins of others needs no model: those pins are simulated.

## The guide

`guide.html` is a part of a page, without `<html>` or `<body>`, shown in the app in a sandboxed frame: with plain tags alone it
looks as the app does, light and dark. It may have its own `<style>` and `<script>`. It loads nothing from anywhere (pictures are
those of the folder), reaches nothing of the app and keeps nothing; a link goes to `https`. A form, a frame or a `<link>` is refused.

What the app gives it:

| Write | For |
|---|---|
| `<figure data-part></figure>` | the drawing of the part, from `part_<id>.json`, with the names of its pins |
| `<tr data-pin="SDA SCL">` | lights those pins of the drawing while the pointer or the keyboard is on the row; the names are those on the drawing |
| `<p class="note">`, `<p class="warning">` | what stands out |
| `<figure>` with `<svg>`, the classes of the parts | a drawing; a `text` in it is a `label` beside the parts or `part-print` on them |
| `<path class="flow" style="--speed:1s">` in a drawing | dashes that run along a wire; `0s` stands still |
| `<figure class="tool">` with `button`, `input type="range"`, `output` | something to try; a pressed button has `aria-pressed="true"` |

Keep it plain: no slogans, no boxes of big numbers, nothing the page says already (the summary, the facts, the datasheet's link).

Colours of a style of your own are the theme's variables (`var(--accent)`, `var(--active)`, `var(--muted)`, `var(--divider)`,
`var(--error)`, `var(--part-red)`), never numbers, so both themes work. Write for someone who holds the part for the first time:

1. `Wiring`: the drawing of the part where there is one, then a table of its pins, then what to beware of;
2. `First steps`, until something is seen to work;
3. each thing it can do;
4. `When it does not work`: a `<details>` for each thing one sees, with what to do.

It starts with the wiring: what the part is good for is said by the summary of `runit-package.json`, above the guide.

## When the build stops

| It says | Do |
|---|---|
| `static variables: x` | Move `x` into the device's struct |
| `not given to packages: f` | `f` is of FreeRTOS, ESP-IDF or the board: use what is listed below |
| `keeps something between calls` | A function of C with a memory (`rand`, `strtok`): `board_random_u32()`, `strtol` |
| `the sources and the descriptors differ` | The lines below it name each difference |
| `holds an address that is not on its own in a word` | A pointer in a packed struct: take the `packed` away |
| `a place on a board has` | The driver is too big for a place in the flash: smaller tables and pictures, or fewer things in one package |
| `does not fit its schema` | The path of the field and what it has to be |

## Before you send it to anyone

- It builds without a warning, and `package.py show` lists what you expect.
- On the simulated board: it can be made, removed and made again; its values follow the controls.
- With the wire pulled out: an error that says what is wrong, no restart.
- Two of them on one board.
- Suspend puts everything it drives into a safe state.
