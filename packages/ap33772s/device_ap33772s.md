# device_ap33772s

Driver of the AP33772S: a USB-C Power Delivery sink on I2C.

## Logic
- Implements three contracts: PD (the charger's offers and the requested profile), voltage regulator (output switch, wanted voltage and current) and power monitor (the output, one channel).
- A request takes the charger's programmable (PPS) profile when it fits, otherwise the highest fixed profile at or below the wanted voltage.
- Own op: the interrupt pin's rising edge. It publishes the protections that tripped (over-voltage, under-voltage, over-current, over-temperature) and new offers from the charger.
- A protection leaves the output off until the next request.

## Flow
- Create: attach to the bus, claim the interrupt pin, wait for the charger's offers and read them, enable the interrupts and drop the flags left over from power-up.

## Constraints
- The output is the board's own supply: reset, suspend and resume leave it alone, because switching it off would cut the MCU's power.
- Without the interrupt pin there are no events.
