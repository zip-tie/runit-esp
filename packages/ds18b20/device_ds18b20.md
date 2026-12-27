# device_ds18b20

Driver of up to eight DS18B20 thermometers on one 1-Wire bus.

## Logic
- Implements the sensor contract: a channel is a sensor, in the order of the addresses, so it is the same after each start.
- All sensors measure at once. Then a step of the timer reads one of them, because a sensor holds the wire, and the timers' task, for 15 ms.
- A reading with a wrong check sum is damaged data, one of ones only is a sensor that left. The others go on.
- With nobody on the wire the sensors are looked for again before each round.

## Flow
- Create: claim the pin as an open drain, find the sensors; with none it fails.
- Each period: start the measurement of all, wait 750 ms (12 bits), read them one by one.
- Suspend ends the round. The last readings stay.
