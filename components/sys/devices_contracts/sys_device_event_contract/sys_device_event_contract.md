# sys_device_event_contract

The bridge between events and devices: the EVENT contract (an op that receives an event) and event subscriptions that deliver into a device op. Neither `sys_event` nor `sys_device` depends on the other.

## Logic

- The contract has one op, "on event". It reaches suspended devices too, so a handler that must stay idle while suspended checks for that itself.
- A subscription binds an event filter to a device and one of its ops: the contract op or one of the device's own ops. It records the device's current generation.

## Flow

1. A matching event runs an inline listener that delivers the event into the device op.
2. Delivery waits for the device lock. If the device was removed or recreated in the meantime, the delivery is quietly skipped.

## Constraints

- Delivery never reaches a different device that reused the same ID, because the generation is checked.
- A subscription ends when it is unsubscribed, or together with the resource that made it (for example a claimed interrupt pin).
