# sys_device

The device registry. A device is an instance of a type (a driver) under an ID, and it is reached only through its ops. The registry runs the ops one at a time per device, tracks which device uses which, and gives back whatever a device took when it goes.

## Logic

- Nothing includes a driver. Each driver registers itself through a link-time set. The one thing a driver may publish is the table of its own ops, for the VM block that runs them.
- Types can also come and go while the board runs: a package adds its own beside those of the firmware. A type has one number on a board, whoever brings it. Types go only when no device is of them, a remote one included, and a CREATE that runs is waited for.
- An op belongs to a contract and has a read side, a write side, or both. Contract IDs are module numbers, and the same number is the module's command key, error module and event module. A device can also have its own ops outside any contract.
- Op flags are part of the contract table:
  - always: runs even while the device is suspended
  - local: C only, refused as a command and on remote devices
  - no-lock: runs outside the device lock, and REMOVE waits for it
  - direct: never served from a cached copy
  - tail: carries a variable-length tail
- Resources: whatever a device takes (pins, bus addresses, timers, controllers) is registered before it is taken and released by the registry, last added first. A driver has no teardown.
- Uses: a device declares the devices it calls. This blocks removal of a used device, sets the order of sweeps and locks, and rejects cycles. Using a remote device is allowed but reported once.
- Owners: a device that hands something out to one device (a pin lock, a bus address) records who took it. Only the owner may use or free it, so a driver reaches what it took only from inside its own ops, never from a task of its own.
- Each ID has a generation, bumped on every CREATE. Steps, event delivery and listeners use it, so an action never reaches a different device that reused the same ID.
- Remote devices are devices on another board, with a known type. Their ops are checked here and sent through the remote hook. Suspend and resume only change their flag.

## Flow

1. A call goes through these stages:
   - The contract's interceptor runs, if there is one. It runs without a lock, may refuse the call or change its arguments, and is told how the call ended.
   - The device lock is taken, with a timeout.
   - Checks: the device exists, the op and side exist, a write is refused while suspended, and a local op is refused when it comes from outside.
   - The handler runs.
   - The lock is released, then the events are published.
2. Step (a timer expiry): the same call, but it only tries the lock. It is skipped without an error when the device is busy, suspended, gone, replaced, or the safe state is on.
3. Event delivery: waits for the lock, runs on a suspended device only for always ops, and is skipped quietly if the device is gone or replaced.
4. CREATE: new generation, a zeroed struct, then the driver's create. On failure, the resources and uses are rolled back.
5. REMOVE:
   - Refused for system devices and for devices that are in use.
   - The device is marked as going away.
   - Calls in flight are waited for.
   - The device is suspended (the safe state is its last state).
   - The resources are released and the slot is freed.
6. Sweep: suspend, resume, reset or remove on every device. One removed by another task since the sweep started is passed by. The remove sweep leaves system devices and those created to be kept (the UART of a link to another board, which the new project may be coming over); a remove of a kept device alone works. A device is handled before the devices it uses (resume goes the other way). Every device is tried, the first error is returned, and one event is published at the end.

## Constraints

- One non-recursive lock per device. It is made by the first CREATE of the ID and stays when the device goes; a call to an ID that never had a device finds no lock, and so no device. A nested call takes locks in use order, which has no cycles, so tasks never deadlock. Re-entering the same device fails. A lock timeout fails the caller instead of blocking it forever.
- Events published inside an op are held until the outermost call releases its last lock. Inline listeners may then lock any device.
- While a suspend sweep runs, every write and CREATE that does not come from a device is refused, and steps are skipped.
- The safe state is a latch in the registry, set and let go by the system module only. While it is set, the same calls are refused, and RESUME too, for one device or all. Ops marked always still run. A device that was being created or resumed when the latch came is suspended before its lock is released, so none slips past the sweep.
- A failed create does not run suspend. Hardware that needs undoing is registered as a resource first.
- Suspend must leave the device fully safe, because REMOVE runs nothing else of the driver.
- A driver never asks for another device's type. It checks whether that device has the op it needs.
- Only SoC drivers touch ESP-IDF drivers. Chip drivers reach the hardware through contracts.
- The lock timeout must exceed the slowest locked op. Longer ops are no-lock.
- At most 64 devices, because use masks have one bit per device.
- The registry knows nothing about the error policy. The policy follows the registry's events.
