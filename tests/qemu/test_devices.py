"""The board's drivers on the simulated hardware (README.md "Simulated hardware"): what is set on a chip or a pin is what
the firmware reads, what the firmware drives is what is shown."""

import json
import os
import re
import struct
import zipfile
from collections import namedtuple
from pathlib import Path

from board import READ, BoardError
from test_firmware import (IO_LEVEL, IO_MODE, IO_MODE_OUTPUT, IO_PWM_DUTY, NO_PIN, PCA9685, BoardTest)

GPIO = 0  # the board's own GPIO device
BUS, CHIP = 20, 21  # the IDs the tests give
SDA, SCL, INT, INT_2 = 8, 9, 14, 15

ESP_I2C, ESP_UART, ESP_SPI, SPI_LCD, LED_STRIP = 0x4C, 0x4D, 0x4F, 0x50, 0x51
TCA6424A, TPS55289, INA3221, AP33772S, DAC53202, ADS7128, DRV8962 = 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x49
DS18B20, DHT22, HCSR04, BME280 = 0x52, 0x53, 0x54, 0x55

IO_FREQUENCY, IO_INTR, IO_VOLTAGE, IO_LOCKED = 0x0103, 0x0106, 0x0107, 0x0109
MODE_INPUT, MODE_INPUT_PULLUP, MODE_PWM, MODE_ADC = 0, 1, 6, 7
RISING, FALLING, BOTH, WINDOW_OUTSIDE = 1, 2, 3, 4
UART_SEND, UART_RECEIVE = 0x0302, 0x0303
HBRIDGE_DRIVE, HBRIDGE_CURRENT = 0x0500, 0x0503
MONITOR_VOLTAGE, MONITOR_CURRENT, MONITOR_ALERT, MONITOR_POWER = 0x0600, 0x0601, 0x0602, 0x0603
VREG_ENABLE, VREG_VOLTAGE, VREG_CURRENT = 0x0700, 0x0701, 0x0702
PD_SETTINGS, PD_OPTIONS = 0x0800, 0x0801
DISPLAY_GEOMETRY, DISPLAY_BACKLIGHT, DISPLAY_HEALTH = 0x0A00, 0x0A01, 0x0A04
READABLE, HEALTH_OK = 0x20, 1
SENSOR_VALUE = 0x0D00
SENSOR_NO_ANSWER, SENSOR_OUT_OF_RANGE = 3, 6  # sys_sensor_errors.h

STRIP_COLOR, STRIP_FILL, STRIP_EFFECT, STRIP_PIXELS = 0xFF00, 0xFF01, 0xFF03, 0xFF06
EFFECT_CHASE = 3

RENDER, SCREEN = 0x35, 0x36  # the modules that draw, and their commands
RENDER_INSTALL, RENDER_RESET, RENDER_ROTATION, RENDER_START, RENDER_TEST_SCREEN = 1, 2, 3, 4, 6
SCREEN_ADD, SCREEN_REMOVE, SCREEN_SET, SCREEN_SHOW, SCREEN_SHOWN = 2, 3, 4, 5, 6
A_SCREEN, A_LABEL, LABEL_TEXT = 0, 2, 5
X, Y, WIDTH, HEIGHT, BG_COLOR = 1, 2, 3, 4, 8  # properties of a widget
RED, BLUE = 0xF800, 0x001F  # as the panel takes them

EVENTS = 0x2E  # the events' module: the key of its commands and of its packets
ANY = struct.pack("<IHH", 0xFFFFFFFF, 0xFFFF, 0xFFFF)

ESP = Path(__file__).resolve().parents[2]
DESCRIBED = {path.stem.removeprefix("sim_"): json.loads(path.read_text(encoding="utf-8")) for path in (
    *Path(__file__).parent.glob("components/sim_hw/descriptors/sim_*.json"), *ESP.glob("packages/*/sim_*.json"))}
SENSORS = {"bme280", "dht22", "ds18b20", "hcsr04"}  # the packages of Sensors; a board has not enough places for all of them
LIBRARY = Path(os.environ.get("RUNIT_LIBRARY", ESP / "dist" / "library"))

Event = namedtuple("Event", "module code source channel data")


def pin(number, device=GPIO):
    return bytes([device, number])


def library(sensors):
    """{slot: image} of the packages of runit-esp, the sensors or the others, for a simulated board: the drivers and their chips."""
    images = []
    for path in sorted(p for p in LIBRARY.glob("runit-*.runitpkg") if (p.name.split("-")[1] in SENSORS) == sensors):
        with zipfile.ZipFile(path) as pack:
            images += [pack.read(f"bin/{name}.bin") for name in ("esp32s3", "simulated") if f"bin/{name}.bin" in pack.namelist()]
    return dict(enumerate(images))


class DeviceTest(BoardTest):
    """A board with its I2C bus and packages of runit-esp, whose every event comes here."""

    packages = library(sensors=False)
    # A change of the MMU's table by one core ends QEMU now and then when the other one runs in a thread of its own.
    # In one thread a core that waits for the other one uses up its whole turn, and the start waits at each of about 1000 reads
    # of the flash: turns counted in instructions are short, and do not depend on the PC's load.
    qemu_args = ("-accel", "tcg,thread=single", "-icount", "shift=4")

    def setUp(self):
        super().setUp()
        self.board.run(1)  # the board makes its own devices after the start
        self.board.service(EVENTS, 1, ANY)

    def make_chip(self, type_id, config, device=CHIP):
        self.board.create(BUS, ESP_I2C, bytes([0]) + pin(SDA) + pin(SCL) + b"\1")
        self.board.create(device, type_id, bytes([BUS]) + config)

    def read(self, op, args=b"", device=CHIP, form="<i"):
        return struct.unpack(form, self.board.device(device, op, args, READ))[0]

    def voltage(self, number, device=CHIP):
        return struct.unpack("<Bi", self.board.device(device, IO_VOLTAGE, bytes([number]), READ))[1]

    def level(self, number, device=CHIP):
        return self.board.device(device, IO_LEVEL, bytes([number]), READ)[1]

    def settles(self, value, read, delta):
        """Waits until `read()` is near `value`: an analog pin of the ESP has a new reading every 10 ms."""
        self.board.wait(f"a reading of {value}", lambda: abs(read() - value) <= delta, 5)

    def events(self):
        found = []
        for push in (p for p in self.board.pushes if p.key == EVENTS):
            tag, source, channel, _, _, size = struct.unpack_from("<IHHQHH", push.data)
            found.append(Event(tag >> 16, tag & 0xFFFF, source, channel, push.data[20:20 + size]))
        return found

    def event(self, contract, code, source=CHIP, channel=0, seconds=3):
        """Waits for one event, and returns its payload's first number."""
        def found():
            return [e for e in self.events() if e[:4] == (contract, code, source, channel)]
        got = self.board.wait(f"event {contract:02X}.{code:02X} of {source}.{channel}, came {self.events()}", found,
                              seconds)
        self.board.pushes.clear()
        return struct.unpack_from("<i", got[0].data)[0] if len(got[0].data) >= 4 else None

    @staticmethod
    def side(control):
        return "output" if control["kind"] in ("output", "display") else "driven" if control["driven"] else "set"

    def fit(self, devices):
        """The controls of each device ({name: its ID}) against how the app groups them (sim_<type>.json)."""
        for name, device in devices.items():
            controls = [c for c in self.board.controls.values() if c["device"] == device]
            placed = [c for group in DESCRIBED[name]["groups"] for c in group["controls"]]
            fits = {(place["key"], place.get("side")): [
                c["id"] for c in controls if place.get("side", self.side(c)) == self.side(c)
                and re.fullmatch(re.sub(r"\{(n|pin)\}", r"\\d+", place["key"]), c["id"].partition(".")[2])] for place in placed}
            with self.subTest(device=name):
                self.assertEqual([], [key for key, found in fits.items() if not found], "a key of no control")
                self.assertEqual(sorted(c["id"] for c in controls), sorted(sum(fits.values(), [])))


class Pins(DeviceTest):
    def test_an_input_follows_what_is_set_and_reports_its_edges(self):
        self.board.device(GPIO, IO_MODE, bytes([4, MODE_INPUT_PULLUP]))
        self.assertEqual(1, self.level(4, GPIO))
        self.board.device(GPIO, IO_INTR, struct.pack("<BBB4H", 4, BOTH, 0, 0, 0, 0, 0))

        self.board.set("0.level_4", 0)

        self.event(0x01, FALLING, GPIO, 4)
        self.assertEqual(0, self.level(4, GPIO))
        self.board.set("0.level_4", 1)
        self.event(0x01, RISING, GPIO, 4)

    def test_the_pins_of_the_flash_and_the_octal_memory_are_no_ones(self):
        locked = struct.unpack("<Q", self.board.device(GPIO, IO_LOCKED, dir=READ))[0]

        memory = range(26, 38)  # SPICS1 to SPID, then SPIIO4 to SPIIO7 and SPIDQS
        self.assertEqual([], [number for number in memory if not locked >> number & 1])
        for number in memory:
            with self.subTest(pin=number), self.assertRaisesRegex(BoardError, "error record"):
                self.board.device(GPIO, IO_MODE, bytes([number, MODE_INPUT]))

    def test_a_debounced_switch_ends_with_the_level_it_has(self):
        self.board.device(GPIO, IO_MODE, bytes([4, MODE_INPUT_PULLUP]))
        self.board.device(GPIO, IO_INTR, struct.pack("<BBB4H", 4, BOTH, 1, 0, 0, 0, 0))

        self.board.set("0.level_4", 0)
        self.board.set("0.level_4", 1)  # inside the 50 ms after the first edge, and no edge follows

        self.event(0x01, FALLING, GPIO, 4)
        self.event(0x01, RISING, GPIO, 4)

    def test_an_output_and_a_pwm_are_shown(self):
        self.board.device(GPIO, IO_MODE, bytes([5, IO_MODE_OUTPUT]))
        self.board.device(GPIO, IO_LEVEL, b"\5\1")
        self.board.device(GPIO, IO_MODE, bytes([6, MODE_PWM]))
        self.board.device(GPIO, IO_FREQUENCY, struct.pack("<BI", 6, 1000))
        self.board.device(GPIO, IO_PWM_DUTY, struct.pack("<BI", 6, 1024))

        self.board.shown("0.level_5", 1)
        self.board.shown("0.frequency_6", 1000)
        self.board.shown("0.duty_6", 250)
        self.board.device(GPIO, IO_LEVEL, b"\5\0")
        self.board.shown("0.level_5", 0)
        self.board.device(GPIO, IO_PWM_DUTY, struct.pack("<BI", 6, 4095))
        self.board.shown("0.duty_6", 1000)

    def test_an_analog_pin_reads_the_voltage_set_and_watches_a_window(self):
        self.board.device(GPIO, IO_MODE, bytes([7, MODE_ADC]))
        self.board.set("0.mV_7", 1234)
        self.settles(1234, lambda: self.voltage(7, GPIO), 3)
        self.board.set("0.mV_7", 3000)
        seen = set()
        while 3000 not in {round(v, -1) for v in seen}:
            seen.add(self.voltage(7, GPIO))
        # One reading may hold samples from before and after the change; a filter would show many in between.
        self.assertLessEqual(len({round(v, -1) for v in seen} - {1230, 3000}), 1)
        self.board.set("0.mV_7", 1234)
        self.settles(1234, lambda: self.voltage(7, GPIO), 3)

        self.board.device(GPIO, IO_INTR, struct.pack("<BBB4H", 7, WINDOW_OUTSIDE, 0, 2000, 500, 50, 2))
        self.board.set("0.mV_7", 2500)

        self.assertAlmostEqual(2500, self.event(0x01, 3, GPIO, 7), delta=3)


class Chips(DeviceTest):
    def test_ina3221_measures_what_is_set_and_warns(self):
        self.make_chip(INA3221, struct.pack("<B2s2sBH", 0x40, pin(INT), pin(INT_2), 0, 10))
        self.board.set("21.voltage_1", 10000)
        self.board.set("21.current_1", 1500)
        self.board.set("21.voltage_3", 3304)
        self.board.run(0.2)

        self.assertEqual(10000, self.read(MONITOR_VOLTAGE, b"\0"))
        self.assertEqual(3304, self.read(MONITOR_VOLTAGE, b"\2"))
        self.assertEqual(1500, self.read(MONITOR_CURRENT, b"\0"))
        self.assertEqual(15000, self.read(MONITOR_POWER, b"\0"))
        self.board.device(CHIP, MONITOR_ALERT, struct.pack("<BBi", 0, 0, 2000))
        self.board.device(CHIP, MONITOR_ALERT, struct.pack("<BBi", 1, 1, 3000))
        self.board.run(0.3)
        self.assertEqual([], [e for e in self.events() if e.module == 0x06])

        self.board.set("21.current_1", 2500)
        self.assertAlmostEqual(2500, self.event(0x06, 4), delta=10)
        self.board.set("21.current_2", 3500)
        self.assertAlmostEqual(3500, self.event(0x06, 5, channel=1), delta=10)

    def test_tca6424a_reads_and_drives_its_pins(self):
        self.make_chip(TCA6424A, b"\x22" + pin(INT) + NO_PIN)
        self.board.device(CHIP, IO_MODE, bytes([3, MODE_INPUT]))
        self.board.device(CHIP, IO_INTR, struct.pack("<BBB4H", 3, BOTH, 0, 0, 0, 0, 0))
        self.board.device(CHIP, IO_MODE, bytes([17, IO_MODE_OUTPUT]))

        self.board.device(CHIP, IO_LEVEL, b"\x11\1")
        self.board.shown("21.level_17", 1)
        self.board.device(CHIP, IO_LEVEL, b"\x11\0")
        self.board.shown("21.level_17", 0)
        self.board.set("21.level_3", 1)

        self.event(0x01, RISING, channel=3)
        self.assertEqual(1, self.level(3))
        self.board.set("21.level_3", 0)
        self.event(0x01, FALLING, channel=3)

    def test_ads7128_measures_what_is_set_and_watches_a_window(self):
        self.make_chip(ADS7128, b"\x10" + pin(INT) + struct.pack("<H", 3300))
        for channel in (0, 5):
            self.board.device(CHIP, IO_MODE, bytes([channel, MODE_ADC]))
        self.board.set("21.mV_0", 1650)
        self.board.set("21.mV_5", 900)
        self.board.run(0.2)
        self.assertAlmostEqual(1650, self.voltage(0), delta=2)
        self.assertAlmostEqual(900, self.voltage(5), delta=2)

        self.board.device(CHIP, IO_INTR, struct.pack("<BBB4H", 5, WINDOW_OUTSIDE, 0, 2000, 500, 50, 2))
        self.board.set("21.mV_5", 2400)

        self.assertAlmostEqual(2400, self.event(0x01, 3, channel=5), delta=3)

    def test_pca9685_shows_its_duties(self):
        self.make_chip(PCA9685, b"\x40" + NO_PIN)

        self.board.device(CHIP, IO_PWM_DUTY, struct.pack("<BI", 2, 1024))
        self.board.device(CHIP, IO_FREQUENCY, struct.pack("<BI", 2, 50))
        self.board.device(CHIP, IO_LEVEL, b"\3\1")

        self.board.shown("21.duty_2", 250)
        self.board.shown("21.duty_3", 1000)
        self.board.shown("21.frequency", 50, within=1)

    def test_dac53202_shows_its_voltages(self):
        self.make_chip(DAC53202, b"\x48")

        self.board.device(CHIP, IO_VOLTAGE, struct.pack("<Bi", 0, 1500))

        self.board.shown("21.output_0", 1500, within=4)

    def test_ap33772s_asks_the_charger_and_reports_a_fault(self):
        self.make_chip(AP33772S, b"\x52" + pin(INT))
        options = self.board.device(CHIP, PD_OPTIONS, dir=READ)
        self.assertEqual([5000, 9000, 15000, 20000],
                         [high for _, kind, _, high, _ in struct.iter_unpack("<BBHHH", options) if kind == 0])

        self.board.device(CHIP, PD_SETTINGS, struct.pack("<II", 12000, 2000))
        self.board.set("21.current", 1200)

        self.board.shown("21.voltage", 12000)
        self.board.run(0.2)
        self.assertAlmostEqual(12000, self.read(MONITOR_VOLTAGE, b"\0"), delta=80)
        self.assertAlmostEqual(1200, self.read(MONITOR_CURRENT, b"\0"), delta=24)
        self.board.set("21.overcurrent", 1)
        self.event(0x07, 5)
        self.board.shown("21.output", 0)

    def test_tps55289_gives_the_voltage_asked_for_and_reports_a_fault(self):
        self.make_chip(TPS55289, b"\x74" + pin(INT) + NO_PIN)

        self.board.device(CHIP, VREG_VOLTAGE, struct.pack("<I", 9000))
        self.board.device(CHIP, VREG_CURRENT, struct.pack("<I", 2000))
        self.board.device(CHIP, VREG_ENABLE, b"\1")

        self.board.shown("21.voltage", 9000)
        self.board.shown("21.limit", 2000)
        self.board.set("21.short", 1)
        self.event(0x07, 3)

    def test_tps55289_gives_the_least_current_limits_as_asked_for(self):
        self.make_chip(TPS55289, b"\x74" + pin(INT) + NO_PIN)
        self.board.shown("21.limit", 200)

        self.board.device(CHIP, VREG_CURRENT, struct.pack("<I", 300))
        self.board.shown("21.limit", 300)

        self.board.device(CHIP, VREG_ENABLE, b"\1")
        self.board.shown("21.limit", 1000)  # the soft rise has its own
        self.event(0x07, 0x10)
        self.board.shown("21.limit", 300)

    def test_drv8962_measures_its_currents_and_reports_a_fault(self):
        pins = [pin(n) for n in (10, 11, 12, 13)] + [NO_PIN] * 4 + [pin(4), pin(5), NO_PIN, NO_PIN, pin(16), pin(INT),
                                                                   NO_PIN]
        config = b"\1" + b"".join(pins) + struct.pack("<I4IIB", 20000, *[0] * 4, 0, 1)
        self.board.create(CHIP, DRV8962, config)

        self.board.device(CHIP, HBRIDGE_DRIVE, struct.pack("<Bh", 0, 2048))
        self.board.set("21.current_1", 1500)

        self.board.shown("0.duty_10", 500, within=5)
        self.settles(1500, lambda: self.read(HBRIDGE_CURRENT, b"\0"), 5)
        self.board.set("21.fault", 1)
        self.board.wait("a fault event", lambda: [e for e in self.events() if e.module == 0x05], 3)

    def test_values_are_kept_from_before_a_chip_is_made_and_after_it_is_removed(self):
        ina = struct.pack("<B2s2sBH", 0x40, NO_PIN, NO_PIN, 0, 10)
        self.board.set("21.voltage_1", 10000)
        self.make_chip(INA3221, ina)
        self.settles(10000, lambda: self.read(MONITOR_VOLTAGE, b"\0"), 0)

        self.board.remove(CHIP)
        self.board.wait("its controls to go", lambda: "21.voltage_1" not in self.board.controls, 3)
        self.board.create(CHIP, INA3221, bytes([BUS]) + ina)

        self.settles(10000, lambda: self.read(MONITOR_VOLTAGE, b"\0"), 0)

    def test_an_address_with_no_chip_does_not_answer(self):
        self.make_chip(PCA9685, b"\x40" + NO_PIN)

        found = self.board.device(BUS, 0x0204, dir=READ)

        self.assertEqual([0x40], [a for a in range(128) if found[a // 8] >> a % 8 & 1])


class Descriptors(DeviceTest):
    """How the app groups the controls (descriptors/sim_<type>.json) against the controls the board has."""

    def test_every_control_has_its_group_and_every_key_its_control(self):
        def ina(critical):
            return struct.pack("<B2s2sBH", 0x40, critical, NO_PIN, 0, 10)
        half_bridges = [pin(n) for n in (10, 11, 12, 13)] + [NO_PIN] * 4 + [pin(4), pin(5)] + [NO_PIN] * 5
        half_bridges[13] = pin(INT_2)
        on_bus = {"tca6424a": (22, TCA6424A, b"\x22" + pin(INT) + NO_PIN),
                  "ina3221": (23, INA3221, ina(pin(6, device=22))),  # its alert drives a pin of the expander
                  "ads7128": (24, ADS7128, b"\x10" + NO_PIN + struct.pack("<H", 3300)),
                  "pca9685": (25, PCA9685, b"\x41" + NO_PIN),
                  "dac53202": (26, DAC53202, b"\x48"),
                  "ap33772s": (27, AP33772S, b"\x52" + NO_PIN),
                  "tps55289": (28, TPS55289, b"\x74" + NO_PIN + NO_PIN)}
        self.board.create(BUS, ESP_I2C, bytes([0]) + pin(SDA) + pin(SCL) + b"\1")
        for device, type_id, config in on_bus.values():
            self.board.create(device, type_id, bytes([BUS]) + config)
        self.board.create(29, DRV8962, b"\1" + b"".join(half_bridges) + struct.pack("<I4IIB", 20000, *[0] * 4, 0, 1))
        self.board.create(30, ESP_UART, struct.pack("<BBIBB", 1, 0, 115200, 0, 1) + pin(17) + pin(18) + NO_PIN * 2)
        self.board.create(31, ESP_SPI, bytes([2]) + pin(38) + pin(39) + NO_PIN + struct.pack("<I", 32768))
        self.board.create(32, SPI_LCD, struct.pack("<BBI", 31, 0, 20000000) + pin(40) + pin(41) + NO_PIN * 2
                          + struct.pack("<HHHHHBBB", 0, 240, 320, 0, 0, 0, 0, 0))
        self.board.create(33, LED_STRIP, pin(16) + struct.pack("<HBB", 8, 0, 100))
        self.board.device(22, IO_MODE, bytes([17, IO_MODE_OUTPUT]))
        self.board.device(GPIO, IO_MODE, bytes([6, MODE_INPUT]))
        self.board.device(GPIO, IO_MODE, bytes([7, IO_MODE_OUTPUT]))
        self.board.run(0.5)
        devices = {name: device for name, (device, _, _) in on_bus.items()}
        devices |= {"drv8962": 29, "esp32s3_uart": 30, "spi_lcd": 32, "led_strip": 33, "esp32s3_gpio": GPIO}

        self.assertEqual(set(devices), set(DESCRIBED) - SENSORS)
        self.fit(devices)


class Sensors(DeviceTest):
    """The sensors: on a wire of their own, whose pulses and edges have times, and on I2C."""

    packages = library(sensors=True)

    def value(self, channel=0, device=CHIP):
        return self.read(SENSOR_VALUE, bytes([channel]), device)

    def becomes(self, value, channel=0, delta=0, device=CHIP):
        """Waits for a value: there is none, an error, until the first measurement is over."""
        def there():
            try:
                return abs(self.value(channel, device) - value) <= delta
            except BoardError:
                return False
        self.board.wait(f"a reading of {value}", there, 10)

    def fails(self, code, channel=0):
        """Waits for the sensor's error."""
        tag = struct.pack("<I", 0x0D << 16 | code).hex(" ")
        def there():
            try:
                self.value(channel)
            except BoardError as error:
                return tag in str(error)
        self.board.wait(f"the error {tag}", there, 10)

    def test_ds18b20_finds_its_sensors_and_tells_when_they_are_gone(self):
        self.board.set("21.sensors", 3)
        for sensor, degrees in enumerate((21500, -10250, 85000), 1):
            self.board.set(f"21.temperature_{sensor}", degrees)
        self.board.run(0.5)  # the controls have a line of their own: they are set before the driver looks
        self.board.create(CHIP, DS18B20, pin(4) + struct.pack("<BH", 3, 1000))
        for channel, degrees in enumerate((21500, -10250, 85000)):
            self.becomes(degrees, channel)

        self.board.set("21.sensors", 0)
        self.fails(SENSOR_NO_ANSWER)

        self.board.set("21.sensors", 1)
        self.becomes(21500)
        self.fails(SENSOR_NO_ANSWER, channel=1)

    def test_ds18b20_is_not_made_with_nobody_on_the_wire(self):
        self.board.set("21.sensors", 0)
        self.board.run(0.5)  # the controls have a line of their own: they are set before the driver looks
        with self.assertRaises(BoardError):
            self.board.create(CHIP, DS18B20, pin(4) + struct.pack("<BH", 1, 1000))

    def test_dht22_measures_what_is_set_and_tells_when_it_is_unplugged(self):
        self.board.set("21.temperature", -7300)
        self.board.set("21.humidity", 81500)
        self.board.create(CHIP, DHT22, pin(4) + struct.pack("<H", 2000))
        self.becomes(-7300)
        self.assertEqual(81500, self.value(1))

        self.board.set("21.unplugged", 1)
        self.fails(SENSOR_NO_ANSWER)

    def test_hcsr04_measures_the_distance_and_tells_when_nothing_is_there(self):
        self.board.set("21.distance", 1234)  # in tenths of a centimetre
        self.board.create(CHIP, HCSR04, pin(4) + pin(5) + struct.pack("<H", 100))
        self.becomes(123400, delta=20)

        self.board.set("21.distance", 5000)
        self.fails(SENSOR_OUT_OF_RANGE)
        self.board.set("21.unplugged", 1)
        self.fails(SENSOR_NO_ANSWER)

    def test_bme280_measures_what_is_set(self):
        self.board.set("21.temperature", 23400)
        self.board.set("21.humidity", 45600)
        self.make_chip(BME280, struct.pack("<BH", 0x76, 100))
        self.becomes(23400, delta=20)
        self.assertAlmostEqual(45600, self.value(1), delta=200)

    def test_every_control_of_the_sensors_has_its_group(self):
        self.make_chip(BME280, struct.pack("<BH", 0x76, 100))
        self.board.create(22, DHT22, pin(4) + struct.pack("<H", 2000))
        self.board.create(23, DS18B20, pin(5) + struct.pack("<BH", 1, 1000))
        self.board.create(24, HCSR04, pin(6) + pin(7) + struct.pack("<H", 100))
        self.board.run(0.5)

        self.fit({"bme280": CHIP, "dht22": 22, "ds18b20": 23, "hcsr04": 24})


class Lines(DeviceTest):
    def make_uart(self, mode):
        self.board.create(CHIP, ESP_UART, struct.pack("<BBIBB", 1, mode, 115200, 0, 1) + pin(17) + pin(18) + NO_PIN * 2)

    def receive(self):
        return self.board.device(CHIP, UART_RECEIVE, struct.pack("<H", 1000), READ)

    def test_a_uart_sends_receives_and_loops_back(self):
        self.make_uart(1)

        self.board.device(CHIP, UART_SEND, struct.pack("<HB", 0, 0) + b"hello\n")
        self.board.wait("hello", lambda: b"hello\n" in self.board.sent.get("21.line", b""), 3)
        self.board.send("21.line", b"answer\n")
        self.assertIn(b"answer", self.receive())
        self.board.set("21.loopback", 1)
        self.board.run(0.1)
        self.board.device(CHIP, UART_SEND, struct.pack("<HB", 0, 0) + b"echo\n")

        self.assertIn(b"echo", self.receive())

    def leds(self):
        """The LEDs of the strip as the user sees them, RGB565."""
        return self.board.pictures.get(f"{CHIP}.picture", {}).get(0)

    def test_an_led_strip_shows_its_colours_and_runs_an_effect(self):
        self.board.create(CHIP, LED_STRIP, pin(4) + struct.pack("<HBB", 4, 0, 100))
        self.board.device(CHIP, STRIP_COLOR, bytes([255, 0, 0, 0]))
        self.board.device(CHIP, STRIP_FILL, struct.pack("<HH", 1, 1) + bytes([0, 0, 255, 0]))
        self.board.wait("a blue LED in the red ones", lambda: self.leds() == [RED, BLUE, RED, RED], 3)
        self.board.device(CHIP, STRIP_PIXELS, struct.pack("<HB", 2, 1) + bytes([0, 0, 255, 0] * 2))
        self.board.wait("two more", lambda: self.leds() == [RED, BLUE, BLUE, BLUE], 3)

        self.board.device(CHIP, STRIP_EFFECT, struct.pack("<Bh", EFFECT_CHASE, 60) + bytes([255, 0, 0, 0]))

        for at in (1, 2, 3, 0):
            want = [RED if i == at else 0 for i in range(4)]
            self.board.wait(f"the light at LED {at}", lambda want=want: self.leds() == want, 3)

    def make_display(self, width=240, height=320, x=0, y=0, panel=0):
        self.board.create(BUS, ESP_SPI, bytes([2]) + pin(12) + pin(11) + NO_PIN + struct.pack("<I", 32768))
        lcd = struct.pack("<BBI", BUS, 0, 20000000) + pin(10) + pin(13) + pin(16) + pin(17)

        self.board.create(CHIP, SPI_LCD, lcd + struct.pack("<HHHHHBBB", 4095, width, height, x, y, panel, 0, READABLE))

    def draw(self, orientation=0):
        """A red screen with a blue box in its top left corner."""
        self.board.service(RENDER, RENDER_INSTALL, struct.pack("<BBIB", CHIP, 0xFF, 65536, 60))
        self.board.service(RENDER, RENDER_ROTATION, bytes([orientation]))
        self.board.service(RENDER, RENDER_START)
        self.board.service(SCREEN, SCREEN_ADD, bytes([1, A_SCREEN, 0]))
        self.board.service(SCREEN, SCREEN_SET, struct.pack("<BBI", 1, BG_COLOR, 0xFF0000))
        self.board.service(SCREEN, SCREEN_ADD, bytes([2, A_LABEL, 1]))
        for prop, value in ((X, 0), (Y, 0), (WIDTH, 40), (HEIGHT, 20)):
            self.board.service(SCREEN, SCREEN_SET, struct.pack("<BBh", 2, prop, value))
        self.board.service(SCREEN, SCREEN_SET, struct.pack("<BBI", 2, BG_COLOR, 0x0000FF))
        self.board.service(SCREEN, SCREEN_SET, bytes([2, LABEL_TEXT]) + b" ")  # a new label has a text
        self.board.service(SCREEN, SCREEN_SHOW, b"\1")

    def sees(self, width, height):
        """Waits for the picture draw() makes on a display of this size."""
        want = [[BLUE] * 40 + [RED] * (width - 40)] * 20 + [[RED] * width] * (height - 20)

        def there():
            rows = self.board.pictures.get(f"{CHIP}.picture", {})
            return [rows.get(row) for row in range(height)] == want
        self.board.wait(f"the picture of {width} x {height}", there, 10)
        told = self.board.controls[f"{CHIP}.picture"]
        self.assertEqual((width, height), (told["width"], told["height"]))

    def test_a_display_shows_what_is_drawn(self):
        self.make_display()
        self.draw()

        self.sees(240, 320)
        self.board.shown(f"{CHIP}.picture", 1000)

    def test_a_turned_display_shows_its_picture_upright(self):
        self.make_display()
        self.draw(orientation=1)

        self.sees(320, 240)

    def test_a_moving_picture_is_seen_whole(self):
        self.make_display()
        self.draw()
        self.sees(240, 320)

        self.board.service(SCREEN, SCREEN_REMOVE, b"\2")  # the screen alone, of one colour
        seen = set()
        for turn in range(60):
            self.board.service(SCREEN, SCREEN_SET, struct.pack("<BBI", 1, BG_COLOR, 0x0000FF if turn % 2 else 0xFF0000))
            self.board.run(0.02 + turn % 4 * 0.01)
            colours = {c for row in self.board.pictures[f"{CHIP}.picture"].values() for c in row}
            if turn > 10:
                self.assertEqual(1, len(colours))
            seen |= colours
        self.assertEqual({RED, BLUE}, seen)

    def test_a_small_glass_shows_its_part_of_the_panel(self):
        self.make_display(170, 320, x=35, panel=1)
        self.draw(orientation=3)

        self.sees(320, 170)

    def test_a_display_is_as_bright_as_its_backlight(self):
        self.make_display()
        self.board.shown(f"{CHIP}.picture", 1000)
        self.board.device(CHIP, DISPLAY_BACKLIGHT, struct.pack("<H", 1024))
        self.board.shown(f"{CHIP}.picture", 250)

    def test_a_display_is_made_and_works(self):
        self.make_display()

        width, height = struct.unpack_from("<HH", self.board.device(CHIP, DISPLAY_GEOMETRY, dir=READ))
        self.assertEqual((240, 320), (width, height))
        self.board.shown("0.duty_17", 1000)
        self.assertEqual(HEALTH_OK, self.board.device(CHIP, DISPLAY_HEALTH, dir=READ)[0])

    def test_a_test_screen_ends_with_the_screen_it_is_on(self):
        self.make_display()
        self.board.service(RENDER, RENDER_INSTALL, struct.pack("<BBIB", CHIP, 0, 65536, 60))
        self.board.service(RENDER, RENDER_START)
        self.board.service(SCREEN, SCREEN_ADD, bytes([1, A_SCREEN, 0]))
        self.board.service(SCREEN, SCREEN_SHOW, b"\1")
        self.board.service(RENDER, RENDER_TEST_SCREEN)
        self.board.run(0.5)
        self.assertEqual(HEALTH_OK, self.board.device(CHIP, DISPLAY_HEALTH, dir=READ)[0])  # in the middle of drawing

        self.board.service(SCREEN, SCREEN_REMOVE, b"\1")
        self.board.service(SCREEN, SCREEN_ADD, bytes([1, A_SCREEN, 0]))
        for label in range(2, 20):  # where the test screen's objects were
            self.board.service(SCREEN, SCREEN_ADD, bytes([label, A_LABEL, 1]))
            self.board.service(SCREEN, SCREEN_SET, bytes([label, LABEL_TEXT]) + b"a text of a label")
        self.board.service(SCREEN, SCREEN_SHOW, b"\1")
        self.board.run(1)

        self.assertEqual(b"\1", self.board.service(SCREEN, SCREEN_SHOWN, dir=READ))
        self.board.service(RENDER, RENDER_TEST_SCREEN)
        self.board.service(RENDER, RENDER_TEST_SCREEN)
        self.board.run(0.3)
        self.board.service(RENDER, RENDER_RESET)
        self.board.run(0.3)
