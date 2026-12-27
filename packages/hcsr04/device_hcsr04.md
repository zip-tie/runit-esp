# device_hcsr04

Driver of the HC-SR04: a distance by ultrasound.

## Logic
- Implements the sensor contract with one channel, in centimetres.
- A pulse of 10 us on the trigger pin; the echo pin is high while the sound is on its way. Its interrupt notes both edges.
- A step takes the echo of the last ping and sends the next one, so nothing waits for the sound.
- No rise is no answer. No fall within the period, or one after the sensor's range, is out of range.

## Flow
- Create: claim both pins. The first ping is one period later.
- Suspend stops the pings. The last reading stays.
