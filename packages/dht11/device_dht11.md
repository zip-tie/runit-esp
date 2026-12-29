# device_dht11

Driver of the DHT11: temperature and humidity on a wire of its own protocol.

## Logic
- Implements the sensor contract with two channels.
- The board holds the wire low for about 20 ms, which wakes the sensor. A timer's step ends it, so no task waits that long.
- The sensor answers with 40 bits, each a low of one length and a high whose length is the bit. The chip's hardware times when the wire falls, and the frame is over when the wire stays high (`frame_us` of the edges): the time from fall to fall is the bit, no interrupt can be late and no task has to wait for the frame.
- The bits are counted from the last fall back: a fall that comes from letting the wire go does no harm.
- Whole degrees and percents come in bytes of their own, the tenths in others. The sign of the temperature is in its tenths.
- At most one fall is no answer. Too few, or a wrong sum, is damaged data; the next period tries again.

## Flow
- The first question comes a second after create: the sensor needs that after its supply.
- A step pulls the wire low, the next one lets it go, the third one takes the frame.
- Suspend lets the wire go and ends a frame on its way. The last readings stay. After a resume a whole period passes before the next question.
