# device_drv8962

Driver of the DRV8962: a quad half-bridge motor driver with no bus; every signal is a pin of another device.

## Logic
- Implements the H-bridge contract (drive, brake, coast, current) and the power monitor contract (a channel's current, only when its current-sense pins are wired).
- Topology: two full bridges or four half bridges.
- Pins: PWM inputs, enables, current-sense outputs (ADC, each armed at the current limit), sleep/reset, fault and a reference (DAC) that sets the chopping current of the whole chip.
- Own ops: the current limit, clearing a fault, a channel's latched fault, the settings that change live, and the pin events.
- A fault (over-current, thermal or under-voltage, external) is latched per channel and published once.
- If configured, a faulted channel is off: it brakes, a drive is refused until the fault is cleared, and a current that is still over the limit brakes it again. If not, it goes on running and drives are taken.
- Clearing pulses the chip's reset and leaves the channel braked. A device reset clears the faults of every channel and brakes them all.

## Flow
- Create: claim the pins, wake the chip, drive the reference (a floating one gives an undefined limit), arm the current windows, brake all channels, claim the fault pin last.
- Suspend coasts every channel (also the last state before remove). Resume leaves them coasted; the next drive engages them.
