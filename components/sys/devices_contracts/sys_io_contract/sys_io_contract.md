# sys_io_contract

The IO contract: device ops that mean the same thing on every device with pins (MCU GPIO, expanders, ADC, DAC). This module also holds the driver side for pin state and for claiming another device's pin.

## Logic

- A pin is (device, pin index). The board configuration decides which device a pin is on, never a driver. The index uses the device's own numbering.
- Ops:
  - level, toggle, PWM duty and frequency, mode, reset, interrupt config, voltage
  - multi-pin reads of levels and voltages
  - available and locked masks
  - lock and unlock, local only
  - fast drive (ISR-safe), an exact pulse and the times of a pin's edges: MCU only, local and optional
  A device lists only the ops it supports.
- A multi-pin read reads each pin the way a single read does. It skips pins that are not set up for that read, so one watch can follow a whole device.
- Values are never clamped. Anything the chip would refuse is refused. Integers only. A device has at most 64 pins.
- An interrupt only arms the pin. On an ADC pin, an edge means a Schmitt trigger defined by thresholds and hysteresis. The contract does not say who receives the events.
- Pin events (rising, falling, ADC window inside or outside) go through the device lane. They are not notify events, because an edge drives code and is not shown to the user on its own.

## Locks and owners

- A device reports every pin it has. Whoever uses a pin for something else locks it. Free pins are the available pins minus the locked ones. No driver reserves pins up front.
- A lock has an owner: the device whose op took it. A write passes when the pin is free or owned by the caller. Anyone else is refused. A pin owned by no device (held by a native peripheral) refuses every write. Reads are always allowed.
- A lock is taken once. Only its owner can unlock it. Lock and unlock also work while the device is suspended.
- A reset that releases pins leaves the locked pins alone.
- MCU GPIO: pins reserved by native peripherals (flash, PSRAM, USB) are locked for no device. Suspend turns off every PWM and makes the unlocked outputs safe.

## Claiming a pin

1. A driver claims every pin it needs (as output, input with event, generic, or peripheral) in its create.
2. The claim declares a use of the pin's device, locks the pin, optionally subscribes an event to one of the owner's own ops, and registers the pin as a resource of the owner.
3. The registry releases the claim on remove or on a failed create: it unsubscribes, unlocks and resets the pin, unless the pin is marked "keep".

## A pin on time

For parts whose protocol is only times (1-Wire, DHT22, an ultrasonic ranger). A task cannot keep them, so the pin's device does.

- A pulse is exact: the interrupts are off for it, for at most 0.2 ms. The caller waits for it. A long one is exact at its end only.
- A level is looked at by the same op at a set time after the pulse, because another call would come too late.
- Edges are noted by the pin's interrupt into the memory of the caller, who looks at them later. So nobody waits for a slow answer. They end before the pin is let go: that memory goes with its device.
- The 1-Wire helper is made of pulses only. Each slot is one, and the pause after it may be longer.

## Constraints

- A driver never releases a pin itself, and it uses claimed pins only from inside its own ops.
- An unused optional pin is a "none" value and is ignored everywhere, so call sites need no checks.
