# provider_ble

One BLE characteristic, carrying data both ways, as a provider.

## Logic

- The characteristic is always both in (client writes) and out (notifications). A direction that is not wanted is simply a missing data matrix link, not a setting.
- Framed carries whole items: session frames, or a stream's. One longer than a packet is cut and joined, whatever the client's MTU. Unframed carries raw bytes: a long item goes in pieces that nobody joins, so it is for a byte stream only.
- Unframed is also a channel of `sys_ble`, under the provider's ID: the program sends and reads whole messages on it, beside what the data matrix carries.
- The provider joins an existing service or creates a new one. A locked service (the board's own) cannot be joined. A service that a provider made stays until the last provider in it is removed, in any order. A characteristic belongs to one provider only.
- The provider is up while a client is connected.

## Flow

1. Create: the service (if new), then the characteristic. The provider takes the characteristic's hook and applies the table. On failure, everything it made is undone.
2. Write from the client: sent out of the provider's port as one message.
3. Port input: sent on the characteristic, waiting a bounded time unless no-wait. Anything not taken is lost.
4. Remove: release the hook (after any call in flight), remove what the provider made, and apply the table.

## Constraints

- No own ops and no lock of its own. The registry serializes the calls.
