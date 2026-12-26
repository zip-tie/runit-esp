# provider_console

The board's console (UART0 plus USB-Serial-JTAG) as a single wired, framed system provider.

## Logic

- The console carries frames on a stream (`link_frame`), as a framed UART port does. Anything that is no frame (boot ROM text, panics, logs) is dropped silently, so host tools can still print it as text.
- The line (drivers, TX queue, tasks) is created on the first create and kept. Only one console provider can exist at a time.
- TX is written to both outputs. UART0 skips frames that do not fit in its buffer, so a slow UART never stalls USB. ESP-IDF now and then reports for a tick that the USB host is gone while it is there: a frame waits a few ms before USB is skipped, and with no host only the first one does. A host that is there and does not read holds up the first frame only: the next ones go to USB only when it takes them at once.

## Flow

1. Created once at boot as a system provider, before the GPIO device, so its UART pins, which it reserves, are locked for every device.
2. RX: the task sleeps until the UART's driver says that bytes came, then reads all of them. USB-Serial-JTAG says nothing, so where it is built in, the task looks every millisecond. The driver takes the bytes out of the UART's FIFO long before it is full, because the interrupt is sometimes held up for a quarter of a millisecond or more and what does not fit is lost. Each valid frame goes out of the provider's port whole. A UART receiver that a restart left behind its line is put right (`uart_fifo`).
3. TX: the port input queues the frame (`link_txq`: urgent first, spare limited to half), waiting a bounded time unless no-wait. A frame that is not taken is dropped. The TX task frames it and writes it out.
4. Remove: after it returns, the RX task never sends out of the port again.
