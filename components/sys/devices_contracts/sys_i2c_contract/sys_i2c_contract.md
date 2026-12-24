# sys_i2c_contract

The I2C contract that every bus implements, plus the client a chip driver uses to reach its bus. A bus is a device: the MCU controller, a mux channel, a bit-banged bus or a simulated bus. This module creates no bus.

## Logic

- Ops:
  - attach an address and detach it
  - transfer
  - probe one address
  - scan all addresses
  - recover a stuck bus
  - raw register access for diagnostics
- Attach, detach and transfer are local, because only driver code reaches them. They also run while the bus is suspended, because a bus has no outputs to make safe and its chips still talk during their own suspend.
- An attached address has an owner: the device that attached it. Only the owner can transfer and detach. A second attach is refused and names the owner.
- Scan runs without the device lock, so its many probes do not block the chips' transfers. Remove waits for a scan in flight.
- Probe, scan and raw are direct, so a remote bus always sends them and never serves them from a cache.
- Raw access attaches the address for that single transfer, so it fails on an address a driver owns.

## Flow

1. The chip's create attaches its address through the client. This declares a use of the bus (the bus cannot be removed while the chip exists, and the chip is suspended before its bus) and registers the address as a resource of the chip.
2. Transfers and register helpers are called only from the owner's ops.

## Constraints

- A sequence of register helpers (read-modify-write) is not atomic on the bus.
- Bus errors are split by cause: no ACK, bus busy, or other transfer failure.
