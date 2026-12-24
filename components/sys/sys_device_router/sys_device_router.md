# sys_device_router

The device registry exposed as router commands. The registry and the drivers never depend on the router.

## Logic

- A command addresses a device ID and an op, and is forwarded as a routed call. Local ops are refused, and so is removing a system device. A direction that is neither read nor write is refused here, so no device and no interceptor sees one.
- A lifecycle write (suspend, resume, reset or remove) sent to the "none" ID is a sweep over every device. A list read sent to "none" returns every device that exists, and marks the remote ones. Any other op sent to "none" is invalid.

## Constraints

- Only frame builders know the frame format. The router registers itself at link time.
