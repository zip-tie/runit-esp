"""The board's drivers on the simulated hardware (README.md "Simulated hardware"): what is set on a chip or a pin is what
the firmware reads, what the firmware drives is what is shown."""

import struct
import unittest
import zipfile
from collections import namedtuple

from board import ESP, READ, TARGET, VM, WRITE, BoardError
from test_firmware import (IO_LEVEL, IO_MODE, IO_MODE_OUTPUT, IO_PWM_DUTY, NO_PIN, PCA9685, BoardTest)

GPIO = 0  # the board's own GPIO device
BUS, CHIP = 20, 21  # the IDs the tests give
INT = 14
if TARGET == "esp32":  # its flash and its PSRAM have GPIO 6 to 11, 16 and 17
    SDA, SCL, PWM_PIN, BRIDGES, CURRENTS, OCP, TX, RX = 21, 22, 19, (25, 26, 32, 33), (34, 35), 27, 23, 18
    MEMORY_PINS = [6, 7, 8, 9, 10, 11, 16, 17]
else:
    SDA, SCL, PWM_PIN, BRIDGES, CURRENTS, OCP, TX, RX = 8, 9, 6, (10, 11, 12, 13), (4, 5), 16, 17, 18
    MEMORY_PINS = range(26, 38)  # SPICS1 to SPID, then SPIIO4 to SPIIO7 and SPIDQS
MOTOR_DUTY = f"0.duty_{BRIDGES[0]}"

ESP_I2C, ESP_UART, LED_STRIP = 0x4C, 0x4D, 0x51
TCA6424A, DRV8962 = 0x42, 0x49
SERVO, DC_MOTOR = 0x48, 0x4B

IO_FREQUENCY, IO_INTR, IO_LOCKED = 0x0103, 0x0106, 0x0109
MODE_INPUT, MODE_INPUT_PULLUP, MODE_PWM = 0, 1, 6
RISING, FALLING, BOTH = 1, 2, 3
HBRIDGE_DRIVE, HBRIDGE_CURRENT = 0x0500, 0x0503
MOTOR_SPEED, MOTOR_STOP = 0xFF00, 0xFF02
UART_SEND, UART_RECEIVE = 0x0302, 0x0303
SERVO_TARGET, SERVO_RELEASE = 0xFF02, 0xFF04

STRIP_COLOR, STRIP_FILL, STRIP_EFFECT, STRIP_PIXELS = 0xFF00, 0xFF01, 0xFF03, 0xFF06
EFFECT_CHASE = 3
RED, BLUE = 0xF800, 0x001F  # as the strip's picture has them

DHT11, SENSOR_VALUE = 0x56, 0x0D00
PACKAGES = 0x3C  # the packages' module
LIBRARY = ESP / "dist" / "library"

EVENTS = 0x2E  # the events' module: the key of its commands and of its packets
ANY = struct.pack("<IHH", 0xFFFFFFFF, 0xFFFF, 0xFFFF)

Event = namedtuple("Event", "module code source channel data")


def pin(number, device=GPIO):
    return bytes([device, number])


class DeviceTest(BoardTest):
    """A board with its I2C bus and built-in drivers, whose every event comes here."""

    def setUp(self):
        super().setUp()
        self.board.service(EVENTS, 1, ANY)

    def make_chip(self, type_id, config, device=CHIP):
        self.board.create(BUS, ESP_I2C, bytes([0]) + pin(SDA) + pin(SCL) + b"\1")
        self.board.create(device, type_id, bytes([BUS]) + config)

    def make_half_bridges(self):
        """A DRV8962 that runs four half bridges: channel 0 is driven by the first of BRIDGES."""
        pins = [*map(pin, BRIDGES), *[NO_PIN] * 4, *map(pin, CURRENTS), NO_PIN, NO_PIN, pin(OCP), pin(INT), NO_PIN]
        config = b"\1" + b"".join(pins) + struct.pack("<I4IIB", 20000, *[0] * 4, 0, 1)
        self.board.create(CHIP, DRV8962, config)

    def read(self, op, args=b"", device=CHIP, form="<i"):
        return struct.unpack(form, self.board.device(device, op, args, READ))[0]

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

    def test_the_pins_of_the_flash_and_the_psram_are_no_ones(self):
        locked = struct.unpack("<Q", self.board.device(GPIO, IO_LOCKED, dir=READ))[0]

        self.assertEqual([], [number for number in MEMORY_PINS if not locked >> number & 1])
        for number in MEMORY_PINS:
            with self.subTest(pin=number), self.assertRaisesRegex(BoardError, "error record"):
                self.board.device(GPIO, IO_MODE, bytes([number, MODE_INPUT]))

    def test_an_output_and_a_pwm_are_shown(self):
        self.board.device(GPIO, IO_MODE, bytes([5, IO_MODE_OUTPUT]))
        self.board.device(GPIO, IO_LEVEL, b"\5\1")
        self.board.device(GPIO, IO_MODE, bytes([PWM_PIN, MODE_PWM]))
        self.board.device(GPIO, IO_FREQUENCY, struct.pack("<BI", PWM_PIN, 1000))
        self.board.device(GPIO, IO_PWM_DUTY, struct.pack("<BI", PWM_PIN, 1024))

        self.board.shown("0.level_5", 1)
        self.board.shown(f"0.frequency_{PWM_PIN}", 1000)
        self.board.shown(f"0.duty_{PWM_PIN}", 250)
        self.board.device(GPIO, IO_LEVEL, b"\5\0")
        self.board.shown("0.level_5", 0)
        self.board.device(GPIO, IO_PWM_DUTY, struct.pack("<BI", PWM_PIN, 4095))
        self.board.shown(f"0.duty_{PWM_PIN}", 1000)


class Chips(DeviceTest):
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

    def test_pca9685_shows_its_duties(self):
        self.make_chip(PCA9685, b"\x40" + NO_PIN)

        self.board.device(CHIP, IO_PWM_DUTY, struct.pack("<BI", 2, 1024))
        self.board.device(CHIP, IO_FREQUENCY, struct.pack("<BI", 2, 50))
        self.board.device(CHIP, IO_LEVEL, b"\3\1")

        self.board.shown("21.duty_2", 250)
        self.board.shown("21.duty_3", 1000)
        self.board.shown("21.frequency", 50, within=1)

    def test_drv8962_measures_its_currents_and_reports_a_fault(self):
        self.make_half_bridges()

        self.board.device(CHIP, HBRIDGE_DRIVE, struct.pack("<Bh", 0, 2048))
        self.board.set("21.current_1", 1500)

        self.board.shown(MOTOR_DUTY, 500, within=5)
        self.settles(1500, lambda: self.read(HBRIDGE_CURRENT, b"\0"), 5)
        self.board.set("21.fault", 1)
        self.board.wait("a fault event", lambda: [e for e in self.events() if e.module == 0x05], 3)

    def test_an_address_with_no_chip_does_not_answer(self):
        self.make_chip(PCA9685, b"\x40" + NO_PIN)

        found = self.board.device(BUS, 0x0204, dir=READ)

        self.assertEqual([0x40], [a for a in range(128) if found[a // 8] >> a % 8 & 1])


class Lines(DeviceTest):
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

    def test_a_uart_port_hears_what_it_sends_with_loopback(self):
        raw, no_parity, one_stop_bit = 1, 0, 1
        self.board.create(CHIP, ESP_UART, struct.pack("<BBIBB", 2, raw, 921600, no_parity, one_stop_bit) + pin(TX) + pin(RX)
                          + NO_PIN * 2)
        self.board.set(f"{CHIP}.loopback", 1)
        self.board.shown(f"{CHIP}.loopback", 1)
        message = bytes(range(200))

        self.board.device(CHIP, UART_SEND, struct.pack("<HB", 100, 0) + message)

        heard = self.board.device(CHIP, UART_RECEIVE, struct.pack("<H", 1000), READ)
        self.assertEqual(heard, message)


class Blocks(DeviceTest):
    """The block that runs a device type's own operations, on real drivers."""

    MOTOR, SERVO = 22, 23  # the devices
    SLOW, FAST, POSITION = 0, 1, 2  # the blocks, each enabled by the boolean of the same number

    @staticmethod
    def setting(block, device, op, value_x10, idle_op):
        """A block that sets `value_x10`, an i16, while its boolean is true, and runs `idle_op` when it stops being so."""
        block_type, change, i16, none = 39, 0, 2, 0xFFFF
        data = struct.pack("<HHHBB18i", device, op, idle_op, 0, WRITE, value_x10, *[0] * 17)
        row = struct.pack("<HBB4B6B2x6f6i4f", op, change, 1, *[0] * 4, i16, *[0] * 5, *[0] * 6, *[0] * 6, *[0] * 4)
        state = data + row + bytes(4)
        head = struct.pack("<HHBBBBBBHH", block, block, block_type, 1, 0, 1, 0, 0, len(state), none)
        return head + struct.pack("<HH", none, block) + state

    def enable(self, *enabled):
        """Writes the three booleans at once, so in one pass."""
        records = [struct.pack("<HHHB", i, 0, 1, i in enabled) for i in range(3)]
        self.board.service(VM, 4, bytes([3]) + b"".join(records))

    def start(self, *blocks):
        boolean, mutable = 6, 1
        self.board.service(VM, 2, struct.pack("<HHHI", 3, 3, len(blocks), 4096))
        self.board.service(VM, 3, bytes([3]) + b"".join(struct.pack("<HHBB", i, 1, boolean, mutable) for i in range(3)))
        self.enable()
        self.board.service(VM, 5, bytes([3]) + b"".join(struct.pack("<HHBB", i, i, 0, 0) for i in range(3)))
        for block in blocks:
            self.board.service(VM, 6, block)
        self.board.service(VM, 8, bytes([5]))

    def make_motor(self):
        """A motor with no ramps on the half bridge of channel 0."""
        self.make_half_bridges()
        self.board.create(self.MOTOR, DC_MOTOR, struct.pack("<8Bb5H", CHIP, 0, 1, 0, 0, 100, 0, 0, 0, 0, 0, 0, 0, 500))

    def patch(self, block, offset, data):
        self.board.service(VM, 11, struct.pack("<3H", block, offset, len(data)) + data + b"\xff" * len(data))

    def test_a_disabled_block_stops_its_motor_and_releases_its_servo(self):
        self.make_motor()
        self.board.create(self.SERVO, SERVO, pin(PWM_PIN) + struct.pack("<3B6H", 0, 0, 0, 0, 180, 90, 500, 2500, 0))
        self.start(self.setting(self.SLOW, self.MOTOR, MOTOR_SPEED, 250, MOTOR_STOP),
                   self.setting(self.FAST, self.MOTOR, MOTOR_SPEED, 500, MOTOR_STOP),
                   self.setting(self.POSITION, self.SERVO, SERVO_TARGET, 1800, SERVO_RELEASE))

        self.enable(self.FAST, self.POSITION)
        self.board.shown(MOTOR_DUTY, 500, within=5)
        self.board.shown(f"0.duty_{PWM_PIN}", 125, within=2)  # 2.5 ms of 20 ms

        self.enable(self.SLOW)  # it runs before the block that stops the motor in this pass
        self.board.shown(f"0.duty_{PWM_PIN}", 0)
        self.board.shown(MOTOR_DUTY, 250, within=5)

        self.enable()
        self.board.shown(MOTOR_DUTY, 0)

    def test_a_parameter_changes_while_the_program_runs(self):
        self.make_motor()
        self.start(self.setting(0, self.MOTOR, MOTOR_SPEED, 250, MOTOR_STOP))
        self.enable(0)
        self.board.shown(MOTOR_DUTY, 250, within=5)
        value, device = 8, 0  # their places in the block's state

        for speed in (500, 750, 1000, 400):
            self.patch(0, value, struct.pack("<i", speed))
            self.board.shown(MOTOR_DUTY, speed, within=5)
        with self.assertRaisesRegex(BoardError, "error record"):
            self.patch(0, device, struct.pack("<H", 0x7FFF))  # no such device can be

        self.patch(0, value, struct.pack("<i", 600))  # the program and its block are as they were
        self.board.shown(MOTOR_DUTY, 600, within=5)


@unittest.skipIf(TARGET == "esp32s3", "QEMU ends now and then when a package's pages are mapped (README.md)")
@unittest.skipUnless(LIBRARY.is_dir(), "needs the packages (tools/package/package.py library)")
class Packages(DeviceTest):

    def install(self, slot, image):
        place = bytes([slot])
        self.board.service(PACKAGES, 5, place)
        self.board.service(PACKAGES, 2, place)
        for at in range(0, len(image), 400):
            self.board.service(PACKAGES, 3, place + struct.pack("<I", at) + image[at:at + 400])
        self.board.service(PACKAGES, 4, place)

    def measures(self, channel, value):
        def there():
            try:
                return self.read(SENSOR_VALUE, bytes([channel])) == value
            except BoardError:  # no reading yet
                return False
        self.board.wait(f"channel {channel} at {value}", there, 15)

    def test_a_package_brings_its_driver_and_the_model_of_its_part(self):
        with zipfile.ZipFile(next(LIBRARY.glob("runit-dht11-*.runitpkg"))) as pack:
            driver, model = (pack.read(f"bin/{name}.bin") for name in (TARGET, f"simulated-{TARGET}"))

        for celsius in (31, 7):  # the second time over the images that are there
            self.install(0, driver)
            self.install(1, model)
            self.board.create(CHIP, DHT11, pin(SDA) + struct.pack("<H", 2000))
            self.board.set(f"{CHIP}.temperature", celsius * 10)
            self.measures(0, celsius * 1000)
            self.measures(1, 45000)
            self.board.remove(CHIP)
