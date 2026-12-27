# device_ads7128

Driver of the ADS7128: an eight-channel 12-bit ADC on I2C with a window comparator per channel and an alert pin.

## Logic
- Implements the IO contract: a channel is a pin. Reads give the voltage, scaled over the configured full scale.
- A channel can be armed as a voltage window (events on leaving or entering it) or as a digital input with a Schmitt trigger (rising above the threshold, falling below threshold minus hysteresis).
- With no window armed the chip converts on request. With one armed it samples on its own and a read returns the latest result.
- The comparator flag repeats on every sample past the threshold, so after a crossing the channel is re-armed to watch for the way back (threshold shifted by the hysteresis). The result is one event per excursion.
- What the channels are set to is kept here, and the chip is brought to it. An I2C error halfway through a change can leave the chip stopped, so until every register is written again the chip counts as out of step: a timer writes them all again, and a read does so first, so it never returns a value from before the stop.
- A change that fails leaves its channel as it was: its caller has the error, and it does not take effect later.
- Own ops: the alert pin's falling edge, which reads the flags and publishes the events, and the retry timer's step.

## Flow
- Create: attach to the bus, reset the chip, claim the alert pin (optional; without it there are no events).
- An alert whose handling failed goes on at the retry, because the pin stays low and gives no new edge. Its event is not repeated. The error is reported once, not at every retry. Writing every register clears the flags: what another channel did meanwhile is told only if it is still past its threshold.
- Suspend stops sampling and the retry. Resume puts every channel back on its entry watch.
