# sys_device_remote

Devices of other boards. A remote device is a local ID that is an alias for a device on another board.

## Logic

- A device command is the same on every board. A call on an alias is that command with the ID swapped, sent to the device's board. That board runs it like any other command and does not know it is a remote use.
- The registry only knows where the device is and passes the call to this module's hook. The session and the watches carry the call.
- How a call goes depends on the link:
  - Wired: reads and writes are sent, and the answer is waited for in the same pass.
  - Wireless: a read is served from a watch's cached copy. The first read creates the watch, and a read before the first value or with a stale copy answers "later". A direct read (one that takes something or costs) is always sent and waited for. A write is sent without waiting, and an error that comes back later is reported as the device's own.
  - After a successful write, the device's cached copies are read again at once. Over a wireless link a read may still return the value from before the write until the new one arrives, about two calls over the link later. A program that must see the effect of its write waits for the value to change.
- A board may use only devices of boards it has a session with. There is no relay: what another board asks for ends on this board.
  - A board's command that names an alias is refused, and so are its watch of an alias's value and its subscription to an alias. It has to use the device on the device's own board. This also keeps two boards whose aliases name each other from waiting for one another.
  - What the registry answers without the device's board stays allowed (suspend, resume, remove, info, ops), so a board's project can be written through another board.
  - Only the command itself is looked at. A device or a stored action of this board may use its aliases, whoever set it off, and so may a sweep.
  - A client's command to an alias goes on to the device's board.
- If the board cannot be reached, the call fails with "remote down". No state is kept, so the next call simply tries again.
- If a wired alias has to go over a non-wired path, this is reported once per board, because the program's timing changed.

## Flow

1. Creating an alias subscribes to its device on the remote board. A board that is reached again gets every one of its subscriptions again.
2. On the device's board, a subscription forwards the device's events and its internal errors (those with no command) to the subscriber:
   - Create and remove events are not forwarded, because the alias's policy would take them as its own.
   - A sweep is sent as that device's own event, for each subscribed device that the sweep changed.
   - Nothing of an alias is forwarded, also when the ID became an alias after the subscription. Otherwise two aliases that name each other would send one event round for good.
3. On the alias's board, incoming frames are mapped to the local ID. Events are published as the alias's events. Errors are reported as the alias's errors, wrapped as remote, so the local policy answers them and stops at the remote boundary.
4. A frame for an alias that no longer exists is answered with UNSUBSCRIBE.
5. A SUBSCRIBE that times out is sent again. One refused by the remote board is reported, and sent again when the board is reached again.

## Constraints

- The task that forwards and takes in frames starts with the first subscription, of a peer here or of this board at another one, and stays. A board that shares no device has no such task, and drops a frame that comes unasked.
- An error of a command stays with whoever sent that command. Subscribers get only internal errors.
- Forwarding only queues work, because a reporter may be a timer task. A frame that the full queue cannot take is lost. The task counts and reports these, whichever way they were going. Frames lost on the link show up as gaps in the session's push counter.
- A session that goes away ends its peer's subscriptions.
- Nothing depends on this module, so it may use all of them.
