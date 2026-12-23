# sys_event_stream

The events as one data matrix port, in both directions.

## Logic

- Out: every event with the notify flag, plus every event a peer follows, is sent urgently without waiting. An event that matches both is sent once.
- In: an event from another board is only passed on to the other linked ports. It is never published here, because its source and channel numbers belong to the sender. For example, another board's SAFE would otherwise stop this board's VM.
- Follow: a peer (the app) can follow an event filter for as long as it wants those events. A filter belongs to its owner and is dropped on UNFOLLOW or when the owner's session ends. The board's own commands cannot follow: they have no session that would end.

## Constraints

- The sending listener runs first, before all other listeners, so an action that stops the board cannot hide its cause.
- A packet whose length does not match an event is dropped.
- `sys_event` knows nothing about ports. That is why this is a separate module.
- The number of followed filters is limited, across all owners together.
