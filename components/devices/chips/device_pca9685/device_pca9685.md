# device_pca9685

Driver of the PCA9685: a 16-channel 12-bit PWM controller on I2C.

## Logic
- Implements the IO contract: a channel is a pin with level, toggle, PWM duty and frequency.
- The PWM frequency is shared by the whole chip. Changing it stops every channel for a moment (the chip has to sleep); the ones that ran go on with their duties.
- An optional output-enable pin (active low) switches all outputs at once.

## Flow
- Create: attach to the bus, switch every channel off (a chip that kept its power over an MCU restart still has the old duties), wake the chip, claim the output-enable pin and drive it to "on".
- Suspend disables the outputs and puts the chip to sleep, every step even if one fails (also the last state before remove). Resume wakes it, starts the channels again that ran before, and enables the outputs.

## Constraints
- On remove the output-enable pin stays an output at its "off" level.
