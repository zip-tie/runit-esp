# device_dac53202

Driver of the DAC53202: a two-channel 10-bit voltage DAC on I2C.

## Logic
- Implements the IO contract: a channel is a pin. Setting the voltage powers the channel up; a pin reset puts it in high impedance.
- Both channels use the 3.3 V supply as reference, gain 1.

## Flow
- Create: attach to the bus, set the reference, all outputs high impedance until a voltage is set.
- Suspend puts both outputs in high impedance. Resume brings back the channels that were on, at their last value.
