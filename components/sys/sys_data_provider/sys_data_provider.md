# sys_data_provider

Registry of providers: the ways bytes leave and enter the board (UART ports, BLE links, MQTT topics, the console). Each provider is a stream port of the data matrix and is controlled only by commands.

## Logic

- A provider carries bytes and does not know what they are. The registry handles the lifecycle only and never looks into a packet.
- Each type is a driver that registers itself. A provider is an instance of a type under a 1-byte ID. Its struct sits in a fixed registry slot that is never freed, so a packet already in flight after REMOVE still lands safely and is dropped.
- The driver reports its capabilities (wired, framed) and whether the line is up. Up and down changes are published as events. Anything that is not data goes through events, never through the data matrix.
- A type can have its own ops beyond the common ones. The app learns these from the type's descriptor.
- The board's own providers are created at boot as system providers and cannot be removed. Code can also create runtime providers for things the board has, for example framed UART devices.

## Flow

1. CREATE: the driver builds the instance and the provider's port joins the data matrix. If there is no room in the matrix, the provider is not created.
2. Send: the matrix hands a packet to the provider's input, which puts it on the line. A no-wait send is dropped at once if there is no room. Otherwise the sender waits a bounded time. Whatever the line does not take is lost silently.
3. Receive: the driver sends incoming bytes out of its own port from its own task.
4. REMOVE: the port leaves the matrix first (its links go with it), then the driver tears down. After that, none of its callbacks run.

## Constraints

- The input runs on the senders' tasks, several at once, with no lock held over it: a no-wait packet never waits behind a sender that waits for room. The driver's queue must take that. Create, remove and own ops of all providers are serialized together, and remove waits until no input runs.
- The input and own ops must never create or remove a provider, because that deadlocks.
- RX runs alongside TX and takes no registry lock, so two providers linked both ways never wait for each other. Whatever RX and TX share, the driver guards itself.
- Events are published deferred, so a listener may create or remove providers.
- A packet in flight across a REMOVE and a new CREATE in the same slot is taken by the new provider. This is an accepted race window.
