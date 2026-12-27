# The firmware in QEMU: tests and the simulated board

Runs the real ESP32-S3 firmware in Espressif's QEMU, with no board, and drives it over its console session as the app
does. Below the drivers there is simulated hardware: a program sets what a sensor sees and the real driver reads it. The
tests here use that board, and so does the desktop app (runit-app, Connection, "Simulated"). The host tests
([../host/README.md](../host/README.md)) check a module's logic; these check what only the real image has: its machine
code, FreeRTOS on two cores with preemption, the tasks' stacks, the heap, the flash.

```sh
python tests/qemu/run.py             # build, then every test
python tests/qemu/run.py -k stack    # only the tests whose name contains "stack"
python tests/qemu/run.py --no-build  # what is built already
```

The first build takes minutes, a later one under a minute, and the tests about ten minutes.

## Requirements

- ESP-IDF v6.1, found by `tools/idf.sh` and `tools/idf.ps1`
- Python 3.10 or later, its standard library only
- QEMU, once: `python $IDF_PATH/tools/idf_tools.py install qemu-xtensa` in an ESP-IDF shell. `run.py` finds it in
  ESP-IDF's tools folder or on `PATH`; `--qemu` or `$QEMU_XTENSA` names another one. On Linux it also needs the packages
  of ESP-IDF's QEMU guide.

## What is checked

- The board starts with no panic, no error and no second start, and every task keeps a margin of its stack. Every test of
  one board ends with this check.
- The stacks are enough under load: devices, a VM program, reported errors, stored records, full logs. The test prints the
  least stack each task has had free (`SYS TASKS`).
- Devices and programs made and removed give all their memory back, and the heap is whole.
- Wi-Fi's start is refused at once, and the board goes on.
- A chip driver works on the test device's simulated I2C bus, and a program drives it.
- Each device's driver on the simulated hardware: what is set is what it reads, what it drives is shown, and an alert, a
  fault or an edge reaches the firmware as its event.
- A stored record is there after a restart.
- A new firmware sent by commands starts after a restart and stays once it is confirmed; one that is not confirmed, or that
  crashes at its start, is taken back; a damaged one is refused.
- A driver that is not in the firmware works from a package, on the same simulated hardware: installed while
  the board runs, there after a restart and with another firmware, refused when it is damaged, for another chip or twice,
  and gone with all its memory. The packages are built with the kit (`tools/package/README.md`).
- Two boards linked over a UART use each other at the same time, by forwarded commands and by each other's devices, and
  every command is answered; a command for a third board is refused at once.

A panic fails the test and shows what the board printed, with its backtrace as files and lines.

## What is not checked

- **Two boards under load**: how fast the emulated boards run depends on the computer, and a call between boards ends after
  a time. That needs boards.
- **Bluetooth and Wi-Fi**: QEMU has no radio. NimBLE is not started, so the stacks of its host and controller tasks, and
  the interrupts of the radio, are not in the numbers. Wi-Fi's driver answers `ESP_ERR_NOT_SUPPORTED`.
- **ESP-IDF's bus and pin drivers, and the wires**: the simulated hardware takes their place, so their interrupts, their
  DMA and an electrical fault are not here. A chip's model knows what its driver uses of the datasheet, no more.
- **The caches**: QEMU has none. It copies a page of the flash when the page is mapped, and `qemu_cache.c` makes it do so again
  where the firmware drops what a cache holds. That the firmware does so where it has to is seen on a board only. The tests of
  packages run both cores in one thread of QEMU: it ends now and then when one core changes the map while the other runs.
- **Time**: QEMU does not count cycles. How long something takes, and races that need the board's exact timing, are
  measured on a board. A busy computer can stop the emulator for a moment while the board's clock runs on: a watchdog,
  such as the program's block limit, may then report what is no fault.
- **The ESP32**: its image builds (`tools/idf.sh -t esp32 -q`) and starts, but QEMU hangs or panics while the store
  reads the flash, where the chip turns its cache off and on. So `run.py` runs the ESP32-S3 only.

## How it works

- `CMakeLists.txt` is a project of its own over `runit.cmake`: the board's components, `config/sdkconfig.<target>` with
  `sdkconfig.qemu` over it, `components/qemu_board` and `components/sim_hw`. It is built into `build_qemu_<target>/`
  (`tools/idf.sh -q`, `tools/idf.ps1 -Qemu`). The firmware's sources are built as they are, with no option or `#ifdef`
  for QEMU.
- `components/qemu_board` replaces at link time (`--wrap`) what QEMU lacks: the ADC's calibration, which would wait for
  ever before `app_main`, NimBLE's start and Wi-Fi's driver. It also adds one command of this image only, the free heap.
- `components/sim_hw` is the simulated hardware, below.
- `twin.py` runs in the build and writes what a program needs to start the board, below.
- `board.py` makes the flash image, starts QEMU, speaks the session on its console and sets the simulated hardware.
- `test_firmware.py` holds the tests of the image, `test_devices.py` the ones of the devices on the simulated hardware, with
  packages of `packages/` on the board from its start (all of them do not fit: the sensors have a class of their own), `test_packages.py` the ones of installing and removing one.
  Each has a board of its own, just started, so they do not depend on each other.
- `test_update.py` holds the tests of the firmware update: the image it sends is the build's own with other bytes in it.
- `test_boards.py` holds the tests of two boards: it starts both and carries the bytes of their UARTs over.

## Simulated hardware

`components/sim_hw` replaces at link time the ESP-IDF calls of I2C, GPIO, LEDC, ADC, SPI, RMT and UART. Everything a user
sets or sees is a control: a voltage, a pin's level, a duty.

| Hardware | What it does |
|---|---|
| The ESP's pins | Inputs with their interrupts, outputs, PWM, ADC |
| INA3221 | Voltage and current of each channel, with the shunt of the device's settings; both alerts |
| ADS7128 | The voltage of each channel, its window and alert |
| TCA6424A | Inputs with the interrupt, outputs |
| PCA9685, DAC53202 | The duties and the voltages they give |
| AP33772S | A charger, plugged in or not, that gives the voltage asked for; the current drawn, the faults |
| TPS55289 | The voltage and current it gives, a fault |
| DRV8962 | The currents it measures and its fault, on the pins of the devices it uses |
| BME280 | What it feels, through the calibration of a real chip |
| DS18B20 | Up to four on one wire, each with its address and temperature; none is a loose wire |
| DHT22, HC-SR04 | What they feel, as the edges the real ones answer with; unplugged |
| Another chip on I2C | Registers that keep what is written; an address of no device does not answer |
| The SPI display (ILI9341, ST7789) | The picture on its glass, upright as it is turned, and its brightness |
| Another chip on SPI | Takes everything that is sent, answers zeros |
| An LED strip | Its LEDs, a picture one pixel high; the pulses are not looked at |
| UART 1 and 2 | What the board sends, what is typed for it, a loopback switch |

An alert or fault line of a chip drives the pin it is wired to, on the ESP or on an expander, so the firmware gets it as
from the chip. A control keeps its value while its device is removed and made again, and takes one before it exists.
The display's module is taken to be as its settings say, so a wrong mirroring, colour order or inversion is not seen; a wrong
place of the glass in the panel's RAM is.

A device with no hardware of its own (a servo, a DC motor, a power mux) needs no model: it works on the pins of others.
To add a chip, write its registers and its controls in a `sim_<device type>.c` of its own that ends with `SIM_MODEL_DEFINE`
(`sim_i2c.h`), or with `SIM_PIN_MODEL_DEFINE` for a part on pins, which hears the pulses of its wire and answers with edges: beside its driver when that comes in a package, which then brings it to the board as an image
(`components/sim_package` has what such a model may use), else in `components/sim_hw`. How the app
shows its controls is `sim_<device type>.json`, in the same package or in `components/sim_hw/descriptors` (`schemas/sim-device.schema.json`): the
groups, in order, with their titles, and which controls are in each. It holds no unit, range or value: those the board
says. A control in no group is shown after them, and a chip without the file has all its controls there. `sync` puts the
files into the app's bundle, and a test here compares them with the controls the board has.

## The hardware's line

It carries lines of text. The board tells on QEMU's standard output, a line in one call to the emulator (semihosting): a
UART takes QEMU as long for each byte, and a moving picture would hold up the firmware. It listens on its UART1, QEMU's
second serial line. The board describes the controls itself, so the program on the other side knows no chip (runit-app
`src/backend/sim/simHardware.ts`, `board.py`).

| Board sends | Meaning |
|---|---|
| `{"boot":1}` | The board has started: every control before it is gone |
| `{"id":"12.voltage_1","device":12,"type":68,"name":"Voltage 1","kind":"input","unit":"V","scale":1000,"min":0,"max":26000,"driven":false,"value":0}` | A control, new or described anew. `value` is in 1/`scale` of `unit`. `kind`: `input`, `switch` (0 or 1), `output`, `serial`, `display` (its `value` is its brightness; it also has the picture's `width` and `height` in pixels, and is described anew when they change). `driven`: another chip drives it, so it cannot be set |
| `{"id":"12.voltage_1","value":10000}` | Its new value |
| `{"id":"12.voltage_1","gone":true}` | Its device is removed |
| `{"id":"30.line","tx":"68690a"}` | What the board sent on a UART, in hex |
| `{"id":"21.picture","row":0,"runs":"f0f800"}` | A row of a display's next picture, in hex: runs of one colour, 3 bytes each, how many pixels (1 to 255) and their RGB565, high byte first. Only rows that changed; all of them after a description |
| `{"id":"21.picture","shown":true}` | The rows since the last one are a whole picture, taken between two of LVGL's: only now they are to be seen |

| Board takes | Meaning |
|---|---|
| `set 12.voltage_1 10000` | The value of an input or a switch |
| `send 30.line 68690a` | Bytes for a UART, in hex |
| `list` | Describe every control again |

An ID is the device's ID, a dot and a key. A key that ends in `_<n>` is of the device's pin or channel n: which of the two,
its descriptor says (`level_{pin}`, `voltage_{n}`).

## Starting the board from a program

The build writes `build_qemu_esp32s3/twin.json`, so a program that starts the board knows neither QEMU's arguments nor
the flash's layout:

- `qemu`: the emulator; `args`: its arguments, where the program puts in `{flash}` and `{efuse}` (files) and `{console}`
  and `{hardware}` (TCP ports on 127.0.0.1 that it listens on: QEMU connects to them). It also reads QEMU's standard output,
  what the hardware tells: the board stands still while nobody takes it
- `flashSize`, and `flash`: the parts of the firmware, each a `file` of the build and `at`, its place in the flash. The
  rest of the flash is 0xFF, or what the board stored in it before
- `efuse`: a file of the build with the chip's fuses
- `packages`: where the packages are in the flash: the first slot, `at`, and the bytes of each, `slot`. A package's image written
  to a slot's start is installed when the board starts

The console speaks the session's frames between the log's text (`components/core/link_frame/link_frame.md`).

QEMU's UARTs now and then keep the last bytes they took until one more comes. So a program that waits for the board sends
something empty on each line it has sent nothing on for a while, also when the board keeps sending: a zero byte on the
console, an empty line to the hardware (`Board._pump()`).

## Adding a test

A new test is a method of `Firmware`, or of `FirmwareRestart` when it restarts the board. One of a device's driver goes
to `test_devices.py`: `board.set()` sets a control and `board.shown()` waits for one. One of two boards goes to
`test_boards.py`: `pair.ask()` sends requests to both at the same time. A module's logic belongs in a host test: it is
faster and says more when it fails. These tests wait for real time, so they give the board longer than it needs and
never check how long something took, but that a refusal came before a call's timeout. When the load in the stack test
does not reach a module's deepest call, add it there.