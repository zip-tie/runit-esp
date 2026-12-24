# router

The tree of routers: a root table of module keys, then each module's own table of operations. No queue, no task, no transport. Drivers and device contracts depend only on `cmd`, never on the router.

## Logic
- A handler takes bytes and returns bytes plus an error chain. It may wait only on its own I/O.
- Each command has a read side, a write side or both. A read changes nothing; a write sets a value or runs an action. With both sides the command is a mirror: the read answers what the write takes.
- A module's commands are one table, the same format as a device contract. Each operation adapts the module's native C API, which stays the source.
- Modules register at link time: the root table is constant, has no size limit and runs nothing before `app_main`. A key registered twice fails to link.
- A module's key is its module number, which is also the number of its errors and events.

## Flow
1. The root looks up the key and calls that module's router.
2. The module router finds the operation and the side the request names, then calls it.
3. A failure at each level is wrapped: the root adds the key, the module adds the operation. The error chain shows the whole route.

## Constraints
- One request, one answer, at most one frame. Longer data is paged by the command itself (the request says where to start).
- Work that takes long, or waits on something outside, is a job: the write starts it and answers at once; progress comes on a stream or by a read.
- Urgent and normal commands run at the same time on different tasks, so every module router must be thread-safe.
- One frame size for every link, shared with the app, so nothing is sized per link.
