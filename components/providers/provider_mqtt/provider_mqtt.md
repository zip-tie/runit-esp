# provider_mqtt

One MQTT channel (a publish topic and a subscribe filter) as a provider. The connection, the send queue and the topic matching belong to `sys_mqtt`.

## Logic

- Each side is optional, but at least one must be set. The subscribe side is a full MQTT filter. The publish topic may end with "+", which takes the level the filter matched in the last incoming message, so replies go back to their sender.
- Framed carries session frames. Unframed carries raw bytes.
- The provider is up while the link is online.
- When the same topic is used in both directions, a framed provider drops its own frames echoed back by the broker, recognised by their source.
- Its own ops read and change the topics live. A new filter is subscribed at once if the link is online.

## Flow

1. Create opens the link channel.
2. An incoming message goes out of the provider's port.
3. Port input is sent through the link (urgent first, spare limited to half), waiting a bounded time unless no-wait. Anything not taken is lost.
4. Remove closes the channel.

## Constraints

- The driver is a channel over the MQTT link of the sys layer. The connection and the send queue stay in the link.
- The echo filter is the provider's, because only the provider reads the session header.
