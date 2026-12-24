# provider_uart

Any UART contract device as a provider.

## Logic

- A framed UART device (the way to another board) gets its provider automatically. The provider ID is derived from the device ID and is low enough for a session to attach. The provider follows the device's create and remove events, checking the generation. It is made and removed in the task that creates or removes the device, before that call returns, so the next command can already attach a session to it.
- A raw UART has no automatic provider, because its bytes belong to the device. Such a provider is created explicitly.
- One provider per UART, because a UART has one reader.
- The provider is wired, and framed when the port is. It is up while the UART exists.

## Flow

1. Create: read the UART's info, then hook in as its reader. If the UART does not exist or already has a reader, the provider is not created.
2. RX: each message goes out of the provider's port.
3. Port input: sent as a frame on the UART, waiting a bounded time unless no-wait. A frame that is not taken is lost.
4. If the UART is removed underneath, the provider forgets the device and goes down. Its sends are lost from then on and never reach a new device with the same number.
5. Remove: release the hook. After it returns, the reader is never called again.

## Constraints

- The device registry does not know that a provider uses the UART, so the UART can be removed under it.
- No own ops and no lock of its own.
