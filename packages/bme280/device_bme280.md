# device_bme280

Driver of the BME280: temperature, humidity and air pressure on I2C.

## Logic
- Implements the sensor contract with three channels.
- One measurement at a time (forced mode), each value taken once: the datasheet's setting for weather. The chip sleeps in between and does not warm itself.
- The readings are corrected with the calibration of the one chip, read at create, by the maker's integer calculations.
- A chip with another ID is refused: a BMP280 has the same registers and no humidity.

## Flow
- Create: check the ID, reset the chip, read the calibration.
- A step starts a measurement, the next one 15 ms later takes all three values.
- A sensor that stops answering is told of once; its channels say so until it is back.
