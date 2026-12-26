# router_queue

Runs this board's commands: queues them, routes them on one of three tasks and hands back every answer. Also sends this board's own calls to other boards.

## Logic
- Commands come from two places: the router's port in the data matrix (a frame from a link) or this board's code (inject). An answer goes back the way the command came: to the port, or to the callback.
- The router keeps nothing about senders: no registry of links, no state per peer. The port or the callback holds that.
- Three rings, each with its task: urgent commands, normal ones of other boards (peer), all other normal ones (work). The client decides what is urgent; the firmware has no fixed list.
- Normal commands run one at a time, whichever of the two tasks has them: the one that runs has the turn. A command that waits for another board gives the turn away, so that board's commands run here meanwhile and two boards never wait for each other. It takes the turn back for its callback, or before the next command of a stored record.
- A module can have its normal commands run on another task, in a lane: a module whose commands wait for what that task holds would hold up everybody's in the turn. The work or peer task takes such a command out in its turn and only hands it on. So it still comes after everything queued before it, and the commands of a lane keep their order; what is queued after it may run before it. While the lane's task has not started, the router task runs the command itself.
- An answer to a port is sent without the turn: it may wait for room on a slow link, and other boards' commands run meanwhile.
- A command of another board ends on this board (`sys_session`, `sys_device_remote` refuse to pass it on), so the peer task does not wait for a third board. Only a stored record or a device here that uses another board's device can make it wait.
- No-reply commands get no answer, but every failure is still reported with its command.
- A refused frame (queue full, bad size) is answered with an error at once.

## Flow: a call to another board
1. The request goes out to a session's port under a new sequence number and takes a call slot.
2. The call ends exactly once: by its answer, its timeout, its link going down, or the waiter giving up. Whoever ends it takes it out of its slot first; a late answer finds nothing and is dropped.
3. The callback gets the data, the remote board's error chain marked as remote, or a local timeout/down error. Every call is answered.
4. A waiting caller has its own limit (the timeout plus a margin), so a wait never hangs, even on a task the answer would need.

## Constraints
- Inject never blocks: it queues the command or returns why it cannot.
- After a timeout only reads are retried; a write without an answer is reported, and the caller reads the state back.
- Urgent work can be run once on the urgent task, for things that must not wait behind commands (the safe state).
- A command that waits for another board holds up the ones behind it in its ring.
- A lane's task sends the answers of its commands, so a slow client holds up that task too.
- The work and peer tasks are not on the core of the render task and the program: there a command would wait for their time slices. The urgent task is, because the radio is not.
- Order is kept within a ring only: a command of another board may run before an earlier one of a client.
