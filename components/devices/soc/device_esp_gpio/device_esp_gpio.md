# device_esp_gpio

The MCU's own pins as one device on the IO contract: digital inputs and outputs, PWM, ADC, edge and threshold events, and the fast drive other drivers use from an ISR. A pin's index is its GPIO number.

## Logic
- One device per board; a second create is refused.
- Reading or driving a digital pin takes no lock shared with the ADC task.
- Pins held by native peripherals (flash, PSRAM, USB) are locked for no device, so nobody can write them. A mode change checks this again for peripherals started later.
- PWM: pins share hardware timers by frequency, one channel per PWM pin. A duty written before any frequency uses the default frequency. Changing the frequency of a pin that shares its timer moves the pin to another timer; a pin alone on its timer is retuned in place. Which timers and channels PWM may use is configurable, so other users can keep theirs.
- ADC: one continuous conversion over the pins in ADC mode. Every 10 ms its own task gives each pin a new reading: the average of the samples of these 10 ms and of nothing older, so a program sees a fresh value on every pass. When the task is late, the oldest samples are dropped. A threshold event fires once its condition holds for a set number of readings in a row, then not again until the reading is back past the hysteresis. Events are published deferred, after the pin lock is released. A failed conversion keeps the last good reading.
- The edges of a frame (EDGES with `frame_us`) are timed by an RMT receiver, taken for that long only: Bluetooth and Wi-Fi hold interrupts up for longer than a bit of a DHT11. With no receiver free the pin's interrupt notes them.
- Edge events with optional debounce. An edge inside the debounce window is not published, but with both edges armed the level is looked at again after the window, and a change is published then: the last event always tells the level the pin has.

## Flow
- Create: lock the reserved pins, install the interrupt service and start the ADC task (both once per boot; they survive a remove).
- Suspend: every PWM goes off, even on a pin another device holds (this chip generates it). Unlocked digital outputs go safe (push-pull low, open-drain released). Values are saved.
- Resume: duties and levels come back; a pin that fails stays suspended so resume can be retried.
- Remove returns every pin to unconfigured, the locked ones too (by then no device uses this one).

## Constraints
- Portable between ESP32 and ESP32-S3 through the SoC capabilities.
