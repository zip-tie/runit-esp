# device_ina3221

Driver of the INA3221: a three-channel shunt and bus voltage monitor on I2C with critical and warning alert pins.

## Logic
- Implements the power monitor contract: voltage, current, power and an over-current alert per channel, published as a warning or a critical event depending on the pin.
- A reversed shunt reads negative; its alert is armed at the negative threshold and takes its pin for that one channel: an alert of another channel on the pin is refused.
- A normal alert latches in the chip until the driver has read it. While the current stays over the limit, the next measurement raises it again, with another event.
- Of a reversed shunt's alert both edges are watched: the rise is the event, then the limit drops by the hysteresis; the fall re-arms the threshold. One event per excursion.
- Own op: an edge of an alert pin.

## Flow
- Create: attach to the bus, reset the chip, claim the alert pins (optional).
- Suspend powers the chip down; reads return the last conversion. Resume clears the alerts latched meanwhile and starts measuring again.
