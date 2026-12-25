# sys_uart_contract

The UART contract that every port implements, and the client a driver uses to subscribe. A port is a device. This module creates no port and knows no provider.

## Logic

- A port serves one of three jobs:
  - a link between boards (a session over the UART provider)
  - the way to a device (a subscribed driver)
  - a raw port read by the app or a stream
  The console is a provider of its own with the same line as a framed port.
- Line modes:
  - framed: frames on a stream, zero-delimited with a CRC (`link_frame`). Anything that is no frame (boot text, noise, cut frames) is dropped silently.
  - raw: messages split at a pause in the line.
  - raw line: messages split at a line feed.
- Sending: a port copies the frame, given in one part or in two, into its transmit queue (`link_txq`), which gives the send flags their meaning. The port's TX task frames it as it takes it, so a sender never waits for the CRC or the encoding.
- One reader at a time: a subscribed device, a C hook (a provider adapter), or a receive/transact call in progress. With no reader, messages wait in the port queue, and the oldest goes when it is full. Readers that compete are refused, and a reader can release only what it holds.
- Send is refused on a port held by a subscriber (except from that subscriber) and on a framed port held by a hook, because raw bytes would break the frames. A C frame send is never refused.
- An RX overflow is published as a notify event. A CRC failure is not an event.

## Constraints

- Every write op runs while the port is suspended, because a port has no outputs to make safe and must keep carrying session frames, including the one that leaves the safe state. Suspend and resume do nothing.
- Waiting ops (send, receive, transact) are no-lock and bounded, so they never hold the device lock.
- A hook is never called again once it has been released. It is told once when the port is removed.
