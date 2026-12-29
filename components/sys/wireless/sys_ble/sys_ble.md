# sys_ble

The board's BLE: a peripheral (one app client, no pairing) and a central (one outgoing link to another board, plus scanning for boards), with a GATT table of 16-bit services and characteristics that changes at run time. The module knows no providers. The BLE providers wrap it.

## Logic

- The module has no service of its own. Providers create services and characteristics. The board's own service is locked after setup and cannot change, because a rebuild would drop the client's subscriptions under its session.
- A characteristic is both a way out (notify or indicate, from a TX buffer) and a way in (client writes). One hook per characteristic hears its writes and the link state.
- Framed characteristics carry frames longer than one packet, cut and joined by `link_frame` (packets with a header byte). A packet out of order, or a frame that is too long, is reported and the frame is dropped. It works at any MTU. A packet is never longer than the longest value of an attribute, even when the MTU has room for more, because the receiver refuses it. Unframed characteristics pass each write through as it is.
- A channel is a raw characteristic used for whole messages: one notification out, one write in, so nothing marks where a message ends. A message longer than the MTU agreed with the client is refused, never cut, and one nobody listens for is not queued. The last message in is kept for readers that poll, each with its own place; a newer one replaces it.
- Send: dropped when no client is connected. Otherwise queued on the characteristic's transmit queue (`link_txq`), with a bounded wait. On a framed characteristic an urgent frame goes before the others; an unframed one keeps the order. Spare sends are refused at once past half the queue, counted in bytes, so the rest stays for answers. Items go out only after the client subscribes. The queues are emptied on disconnect.
- One BLE task sends for both links, an item of each in turn. After a bounded number of items it looks at its other work, so a busy link holds up neither the other link nor a table change. It never waits for NimBLE's buffers: an item whose next packet finds none stays its link's, is tried again every few milliseconds, and goes on where it stopped. It is dropped when the link ends, or when the client no longer takes the characteristic.
- NimBLE keeps the unsent packets of all connections in one pool and serves the connections in a fixed order. The client therefore gets another packet only while that pool is nearly empty, so a slow client's backlog stays in its own queue and does not stop the central link.
- Table changes are staged and applied on the BLE task, with a short delay when a client is connected, so the answer to the command that asked goes out first. Changes to a live service rebuild it, and the client sees "service changed". An operating system may drop every handle it holds then, so a client that asked for the change had better disconnect after the answer and connect again: it finds the new table. Removals are applied first. UUIDs are unique.
- A service that NimBLE refuses does not keep the others from going live. Its error is reported once, and it is tried again every few seconds until it works or is removed. A change made while a service is being added belongs to the next apply.
- The advertising carries the board's service and name. The name follows the board identity and updates when the identity changes. There is one client at a time, and a central is the client once it writes or subscribes to a characteristic. Until then the board goes on advertising.
- Central: scanning without blocking, an outgoing link with automatic reconnect, discovery, subscription, and framed TX and RX. The link runs at the shortest connection interval the radio has room for (7.5 ms; 8.75 ms when an app is connected first), whatever the peer asks for: boards call each other one command at a time, and a call takes two intervals. It sends like a framed characteristic; frames are dropped until the peer is subscribed.
- NimBLE does one connect attempt or scan at a time, and a cancelled attempt ends only later, with an event. NimBLE tells of a connection only after the peer's first answer: when the peer goes before that, a disconnect is all that comes, and it ends the attempt. A scan asked for during an attempt therefore cancels it and waits for its end. The link is tried again after the scan.
- A closed link still has events to come. Links are numbered, so these never count for the link opened next.

## Flow

1. Boot: the services staged so far are added, then the stack, advertising and the BLE task start. Later provider changes are applied live.
2. Connect: the board asks only for connection parameters. MTU, PHY and packet length are left to the central, because competing requests can stall the link.
3. A central that only connects, or looks through the services, may stay as long as it likes, but the next central that connects takes its place. So a PC that reconnects on its own does not hide the board from the app.
4. The first write or subscription makes the central the client: advertising stops, and another central that still gets in is turned away.
5. Disconnect: buffers, subscriptions and half-joined frames are dropped, a pending table change is applied at once, advertising restarts, and the hooks hear "down".

## Constraints

- Hooks run one at a time, outside the table lock, and must not block. A released hook is never called again.
- NimBLE calls that wait on the host run without the table lock.
- NimBLE calls back without a lock, so it knows a characteristic by its UUID, which is looked up on each call. A removed characteristic is freed after the hook call in flight.
- Errors on the host or BLE task have no caller, so they are reported.
- A queue goes with its characteristic or its link, so it is used under the table lock only. A sender that waits for room therefore looks again every few milliseconds instead of sleeping in the queue.
