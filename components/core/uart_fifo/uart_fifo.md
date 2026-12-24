# uart_fifo

Puts right the receive FIFO of a UART that hands its bytes over late.

## Logic

- ESP-IDF resets the FIFO when the driver is installed, when its input is flushed and after an overflow. A byte that comes in at that moment leaves the FIFO's read and write pointers apart, with its count at 0. From then on every byte that comes in takes an older one out: the receiver stays the same few bytes behind for good, so a command is answered only when the next ones come.
- An empty FIFO whose pointers differ is in that state. It is reset again. The line is quiet then, so the reset holds; when it does not, the next call repeats it.
- What the FIFO held back is lost: it is older than what the peer waits for, and its frames are cut.

## Constraints

- Whoever reads a UART calls this in its receive loop, once it has read what there was. It costs two register reads when there is nothing to put right.
