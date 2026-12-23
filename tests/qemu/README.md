# Firmware tests in QEMU

Runs the real ESP32-S3 firmware in Espressif's QEMU, with no board, and drives it over its console session as the app
does. The host tests ([../host/README.md](../host/README.md)) check a module's logic; these check what only the real
image has: its machine code, FreeRTOS on two cores with preemption, the tasks' stacks, the heap, the flash.

```sh
python tests/qemu/run.py             # build, then every test
python tests/qemu/run.py -k stack    # only the tests whose name contains "stack"
python tests/qemu/run.py --no-build  # what is built already
```

The first build takes minutes, a later one under a minute, and the tests about 20 seconds.

## Requirements

- ESP-IDF v6.1, found by `tools/idf.sh` and `tools/idf.ps1`
- Python 3.10 or later, its standard library only
- QEMU, once: `python $IDF_PATH/tools/idf_tools.py install qemu-xtensa` in an ESP-IDF shell. `run.py` finds it in
  ESP-IDF's tools folder or on `PATH`; `--qemu` or `$QEMU_XTENSA` names another one. On Linux it also needs the packages
  of ESP-IDF's QEMU guide.

## What is checked

- The board starts with no panic, no error and no second start. Every test ends with this check.
- Every task keeps a margin of its stack under load: devices, a VM program, reported errors, stored records, full logs.
  The test prints the least stack each task has had free (`SYS TASKS`).
- Devices and programs made and removed give all their memory back, and the heap is whole.
- A chip driver works on the test device's simulated I2C bus, and a program drives it.
- A stored record is there after a restart.

A panic fails the test and shows what the board printed, with its backtrace as files and lines.

## What is not checked

- **Bluetooth and Wi-Fi**: QEMU has no radio. NimBLE is not started, so the stacks of its host and controller tasks, and
  the interrupts of the radio, are not in the numbers. Wi-Fi's tasks start at the first connect, which no test makes.
- **Real buses, pins and chips**: QEMU has no I2C, SPI or GPIO matrix. Devices run on the test device
  (`device_testdev.md`). The display and its render task do not run.
- **Time**: QEMU does not count cycles. How long something takes, and races that need the board's exact timing, are
  measured on a board.
- **The ESP32**: its image builds (`tools/idf.sh -t esp32 -q`) and starts, but QEMU hangs or panics while the store
  reads the flash, where the chip turns its cache off and on. So `run.py` runs the ESP32-S3 only.

## How it works

- `CMakeLists.txt` is a project of its own over `runit.cmake`: the board's components, `config/sdkconfig.<target>` with
  `sdkconfig.qemu` over it, and `components/qemu_board`. It is built into `build_qemu_<target>/` (`tools/idf.sh -q`,
  `tools/idf.ps1 -Qemu`). The firmware's sources are built as they are, with no option or `#ifdef` for QEMU.
- `components/qemu_board` replaces at link time (`--wrap`) what QEMU lacks: the ADC's calibration, which would wait for
  ever before `app_main`, and NimBLE's start. It also adds one command of this image only, the free heap.
- `board.py` makes the flash image, starts QEMU and speaks the session on its console.
- `test_firmware.py` holds the tests. Each has a board of its own, just started, so they do not depend on each other.

## Adding a test

A new test is a method of `Firmware`, or of `FirmwareRestart` when it restarts the board. A module's logic belongs in a
host test: it is faster and says more when it fails. These tests wait for real time, so they give the board longer than
it needs and never check how long something took. When the load in the stack test does not reach a module's deepest
call, add it there.
