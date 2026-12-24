# device_tps55289

Driver of the TPS55289: an adjustable buck-boost voltage regulator on I2C with an enable pin and a fault/interrupt line.

## Logic
- Implements the voltage regulator contract: enable, voltage and current limit, with ready, over-voltage, over-current and short-circuit events.
- Own ops: the chip's protection settings, the rise step and the interrupt line's falling edge.
- Soft rise: an enabled output starts at a low current limit and steps up from a timer to the target voltage. After a settle window the wanted limit is applied, the over-current latched by the inrush is cleared and ready is published. A step skipped while the device is busy repeats on the next tick.
- Over-current during a rise is the inrush and is not reported; an overload that persists after settling is.
- A failed enable leaves the rail off and disabled, so the next one tries again.
- Voltage changes use the slowest slew, so output capacitors charge gently.
- Reset goes back to the create defaults with the rail off.

## Flow
- Create: defaults (5 V, minimum current, default protection), drive enable high and keep it there (the chip answers on the bus only while enabled), attach, claim the interrupt line, write the settings. The rail stays off until enabled.
- Suspend (also the last state before remove): output off and enable low; the enable state is kept.
- Resume: enable high, every setting written again; an enabled rail soft-rises. A failed resume leaves it off.
