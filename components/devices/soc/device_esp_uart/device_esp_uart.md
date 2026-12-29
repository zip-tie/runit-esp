# device_esp_uart

The MCU's UART controller as a port device implementing the UART contract. A port is made with any controller, line mode, rate and pins: a link to another board, the way to a device, or a raw port.

## Logic
- Each port has its own receive ring, its own transmit queue (`link_txq`, with an urgent lane) and two tasks, one reading and one sending; they live as long as the port.
- The sending task copies a frame out of the queue before it writes it, so the queue has room again while a slow line is still busy with the frame.
- What only the port's tasks touch (the receive queue, the message being joined, the frame being written) is in PSRAM.
- Receive splits the stream into messages by the line mode: framed (a zero ends a candidate; one longer than any frame is dropped there), raw line (a line feed ends it, a carriage return before it is dropped) or raw. A full-size chunk is a message too.
- Each message goes to the current reader (a subscribed device's op, or a C hook), otherwise into the port's queue. Flushing drops what came in so far, in the queue and in the reader task.
- The driver takes the bytes out of the controller's FIFO long before it is full, because the interrupt is sometimes held up and what does not fit is lost.
- A pause in the line ends a raw message. The driver's word of it is lost when its event queue is full, so a line that stays silent ends the message too.
- An overflow is published as an event.
- After a start, a flush or an overflow the controller may hand its bytes over late for good. The reading task looks for that and puts it right (`uart_fifo`); the message being received is dropped.

## Flow
- Create: claim the pins, register the port as a resource first (so a create that fails half-way releases what it made), install the driver, start the tasks.
- Suspend and resume do nothing: suspended, the port keeps carrying session frames.
- Remove: the tasks end first, then the hook is told the port is gone.

## Constraints
- Portable between ESP32 and ESP32-S3 through the SoC capabilities.
