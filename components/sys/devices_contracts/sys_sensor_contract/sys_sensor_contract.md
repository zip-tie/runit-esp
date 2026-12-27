# sys_sensor_contract

The SENSOR contract: one op that means the same on every device that measures something. It is a contract and its errors, and holds no state.

## Logic

- A sensor has channels, one for each thing it measures. Its descriptor names them with their units, so whoever knows this op knows every sensor.
- A value is a whole number in thousandths of the channel's unit.
- A read answers the last reading at once. A sensor that takes long measures from its timer, not in the read.
- A driver keeps each reading with its state (not yet, good, no answer, damaged, out of range); one helper makes the answer or the error of it, so all sensors say the same.
- An old value never stands in for a missing one: before the first reading, and when the sensor stopped answering, the read is an error.

## Constraints

- Readings stay allowed while the device is suspended: they are the last ones.
- A voltage, a current or a power is the power monitor contract's, which has alerts.
