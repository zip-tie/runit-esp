# device_dht22

Driver of the DHT22 (AM2302): temperature and humidity on a wire of its own protocol.

## Logic
- Implements the sensor contract with two channels.
- The board pulls the wire low for a bit over 1 ms. The sensor answers with 40 bits, each a low of one length and a high whose length is the bit. The chip's hardware times when the wire falls, and the frame is over when the wire stays high (`frame_us` of the edges): the time from fall to fall is the bit, no interrupt can be late and no task has to wait for the frame.
- No fall after our own is no answer. Too few, or a wrong sum, is damaged data; the next period tries again.

## Flow
- The first question comes a second after create: the sensor needs that after its supply.
- A step asks, the next one 10 ms later takes the frame.
- Suspend ends a frame on its way. The last readings stay.
