# sys_spi_contract

The SPI contract that every bus implements, plus the client a chip driver uses to reach its bus. A bus is a device (the MCU controller or a simulated bus); a chip on it is known by its chip select.

## Logic
- Ops: attach a chip select (with mode, clock and queue depth), detach it, a blocking transfer, a queued transfer, a batch of queued transfers.
- All ops are local (only driver code reaches them) and run while the bus is suspended, because chips still talk during their own suspend.
- An attached chip select has an owner: only it runs transfers on it; a second attach is refused and names the owner.
- A transfer sends, then reads, in one chip select; in duplex mode both run at once with equal lengths.
- Each chip has its own queue: its transfers run in order; transfers of two chips may interleave, one whole transfer at a time.
- A blocking transfer first waits for the chip's queued ones. A queued transfer returns at once and signals its end from the transfer-done interrupt (used by display flush).
- At most one chip per bus may have no chip select line.
- No events.

## Flow
1. The chip's create claims its chip-select pin, then attaches through the client. This declares a use of the bus (the bus stays while the chip exists, the chip is suspended before the bus) and registers the chip select as a resource of the chip.
2. On remove or failed create the registry detaches: it waits for the queue, then the chip select is free, even if the wait times out.

## Constraints
- Waiting for the queue is bounded to half the registry's lock timeout: a driver keeps each transfer well under it. A blocking transfer that times out is not run.
- Transfer callbacks run in an ISR: they only set a pin or wake someone, never call the device registry.
