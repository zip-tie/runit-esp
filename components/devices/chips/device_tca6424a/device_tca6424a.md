# device_tca6424a

Driver of the TCA6424A: a 24-pin I/O expander on I2C with an interrupt line and an optional reset pin.

## Logic
- Implements the IO contract: mode, level, toggle, pin reset, interrupt config and multi-pin levels.
- Registers are kept as last written; the chip is not read back. A write that failed is not kept, so a later write of another pin does not carry it.
- Own op: the interrupt line's falling edge. It reads the inputs and publishes a rising or falling event for each armed pin that changed.

## Flow
- Create: every pin an input with its latch low (a pin that becomes an output starts low), release reset, attach to the bus, write the start state (without a reset pin the chip keeps its registers over an MCU restart), claim the interrupt line, cache the inputs.
- Suspend: disarm the interrupt line, then hold the chip in reset, or make every pin an input when there is no reset pin. Every step runs.
- Resume: release reset, restore the registers, arm the interrupt line, publish what changed on armed pins meanwhile.

## Constraints
- Reset is released before the bus probe: after a suspend an MCU restart finds the chip still in reset.
