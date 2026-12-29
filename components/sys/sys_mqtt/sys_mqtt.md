# sys_mqtt

The board's MQTT link: one TCP socket and MQTT session to a broker, kept up by a single worker task, carrying channels (topic pairs) for the MQTT providers.

## Logic

- The link owns the client, the socket, the send queue and the channels. Nothing else reaches the client. The provider driver lives in the providers layer.
- The client ID is given once, at the set-up, and is unique to the board. A broker closes the connection of a client when another one comes with the same ID, so two boards that share an ID would keep throwing each other out.
- The link starts off at boot. It is wanted from CONNECT (sent by the app or the boot record) until DISCONNECT. The status reports whether it is enabled.
- The link waits for Wi-Fi and never starts it, so it never undoes a Wi-Fi disconnect and never races a Wi-Fi connect.
- A channel has a subscribe filter, which is a full MQTT filter, and a publish topic. A message goes to every channel whose filter matches it. A filter shared by several channels is subscribed at the broker once, and unsubscribed only when the last of those channels closes.
- A reply topic ending in "/+" takes the level matched by the last "+" of the subscribe filter, so a reply goes back to the peer that wrote. When nothing matches, the reply is dropped.
- A send on a channel that is not open, or that publishes on no topic, is an error: nobody would ever get the message.
- Topics are checked when they are set. A publish topic must not contain wildcards, apart from a trailing "/+", because publishing to a wildcard makes the broker close the board's whole session.
- Firmware code can publish on any topic without a channel. Receiving always needs a channel.
- Each channel's reader is told the link state, online or not.

## Flow

1. Worker states:
   - offline: waits for a retry time and for Wi-Fi to be connected. A connect request skips the retry time, also one that comes while a try is failing
   - connecting: the socket is open, CONNECT has been sent, and the worker waits for the CONNACK
   - online
   A disconnect request is checked before every turn, so a link that is still connecting stops without ever going online.
   Every connection starts with a fresh decoder: the last one may have ended inside a packet.
2. While the link is not wanted, the worker sleeps without a timeout. While it is wanted, the worker polls, to notice Wi-Fi coming up.
3. Send: the message is queued together with its topic (`link_txq`: urgent first, spare limited to half), and the worker publishes it. The caller chooses how long to wait for room in the queue. A message whose publish fails is lost; the ones behind it go out after the reconnect.

4. Time limits: the broker has the connect timeout to answer the CONNECT, whatever the keep-alive. Online, a ping goes out when nothing was sent, or nothing came, for the keep-alive time, and its answer has as long. So a dead link is noticed while the board keeps publishing.

## Constraints

- Nothing is queued before the link has first been online, so no stale messages are flushed on the first connect.
- The worker's stack and the send queue are created on first use and then kept. A board that never uses MQTT spends no RAM on them.
- A packet that is longer than the RX buffer is reported and skipped. The session stays up.
- A filter the broker refuses is reported. The session stays up for the other channels.
- A channel subscribes on its owner's task, so the worker closes the socket only after the client let go of it.
- Channel state lives in the link, so the provider slots stay small.
- The link never asks for Wi-Fi, it waits for it. Wi-Fi is wanted by the app or the boot, and two owners would race.
- The link is off at boot and wanted only from a connect to a disconnect, so a board that wants Wi-Fi alone does not keep trying a broker.
- A filter heard by several channels is subscribed once and unsubscribed with its last channel.
- A publish topic has no wildcard, because publishing one makes the broker close the board's session.
