# link_txq

The transmit queue of a link. Any task queues a frame; the link's one writer task takes the frames out and sends them. Every link that uses it treats the send flags the same way.

## Logic
- Two lanes, normal and urgent. The writer always takes an urgent frame first; within a lane the order is the order of queueing. A link may have no urgent lane: its urgent frames then go in turn.
- A frame that may be lost (spare) takes at most half of its lane, so telemetry never uses up the room that answers need. Bytes are counted, not frames, with the frame the writer still holds and the padding at a wrap.
- A frame is queued from its parts, so a sender adds a checksum or puts a topic before a payload without a buffer of its own.
- The queue knows no format. The writer turns the frame it took into what goes on the link.
- A lane is a ring of whole frames: one frame is always one contiguous piece, and the writer reads it in place.
- A queue is a handle. What it is built on is known to its source alone, so it can change without touching a link.

## Flow
1. A sender picks the lane by the flags, and a spare frame past half is refused at once.
2. It waits for room, copies the frame in and wakes the writer.
3. The writer takes the frame, sends it and gives it back. Only then is its room free.
4. With nothing queued the writer sleeps until a frame comes or its owner wakes it. A wake while it is awake ends its next sleep, so none is lost.

## Constraints
- The writer is a loop: its sleep may end with nothing to send.
- One writer. Any number of senders, on tasks only: the frames are in PSRAM, which an ISR may not touch.
- A driver that sends a frame outside its writer's call (DMA, an ISR) copies it first.
- A frame is at most half of its lane, less its header, so a lane holds at least two of the longest frames.
- Urgent frames have no limit of their own: a steady stream of them holds up the normal lane.
- A sender may wait while the writer works, so it holds no lock that the writer takes.
- The owner ends its senders and its writer before it frees the queue. Freeing does not wake a sender that waits.
