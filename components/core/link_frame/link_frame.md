# link_frame

The framing of a link: how whole frames go over a link that carries packets or bytes, and come out whole on the other side. Every link that needs it uses this one, so a frame looks the same on all links of a kind.

## Logic
- What the framing adds depends on what the link keeps apart by itself:
  - nothing to add: the link has whole messages, or its receiver takes the pieces as they come. The bytes go as they are.
  - packets: they arrive whole and in order, but a frame may need several. Each packet gets one header byte with a first and a last flag and a counter.
  - stream: bytes with noise, boot text and losses among them. The frame gets a CRC16 and is COBS-encoded, so a zero byte is only ever a border. One zero goes before the frame, to end whatever came before it, and one after it.
- Out, a frame is cut into the pieces the link takes. The size of a piece is asked for each time, because a link's packets may change their size. A stream takes the whole frame at once.
- In, a receiver joins what comes and says when a frame is whole. It tells of a packet that is out of order and of a frame that is too long, and the link reports them in its own words. On a stream bytes that are no frame are normal, so they are dropped silently.
- After a loss everything is dropped up to where a frame can start: the next first packet, or the next zero. A link that knows it lost bytes says so. A stream that starts over takes its first bytes as a frame's, because a peer may leave out the zero before it.

## Constraints
- Bytes only: no link, task, lock, time or memory of its own. A receiver's buffer is its owner's.
- The packet kind has no checksum and no way to ask for a packet again: it is for links that lose nothing inside a connection. The counter only finds a packet that is missing.
- The limit of a frame is the one of every frame. A shorter buffer limits a packet receiver to shorter frames.
- One task uses a way in or a way out at a time.
- A stream frame is decoded in the receiver's buffer, so the buffer has room for the encoded frame.
- A frame stays valid until the next bytes are given to its receiver.
