# sys_session

Sessions: the board's peers. A session is the peer behind a framed provider (a board or a client), known from its hello. It is a set of data matrix ports: the session port, linked both ways with the provider, plus one sub-port for each module it exposes.

## Logic

- No routing, no task, no queue. A frame goes out through the sub-port of its module, and the links decide where it goes. Incoming work runs on the sender's task. Timeouts run on a safety timer, which no slow timer callback delays.
- IDs:
  - A board ID is the board's place in the project. It is set by the app and kept in NVS, and it is not the board's identity, so a swapped board takes over the same place.
  - "No ID yet" is allowed on any number of sessions.
  - Clients pick IDs from their own range.
  - No two open sessions may have the same ID, and nobody may claim this board's own ID.
- Attach turns a framed provider into a session with its sub-ports:
  - the router sub-port for commands
  - one sub-port per stream module for PUSH frames
  A board session (slave or master role) gets its sub-ports and links from the board's role table, so two boards attached to each other are fully wired without further commands.
  The same attach repeated is a no-op, because a stored record runs at every start. A different attach on the same provider is refused.
- A session lasts until DETACH. Provider down, provider removed or provider re-created only end the open session, and attach, sub-ports and dead-man all stay.
- Outgoing frames are sent only on an open session. A frame with no source is stamped with this board's ID.
- A PUSH of another board that this board passes on keeps its source and goes to clients only, never to a board. A board's streams are therefore heard one hop away, and boards linked in a ring do not send them round.
- PUSH frames are sent no-wait using spare room only, so telemetry never takes the room that answers or control frames need. Each PUSH gets a sequence number, counted separately for normal and urgent frames. The receiver detects gaps.
- Incoming frames:
  - A frame whose source is not the peer is dropped.
  - A PUSH without a source is tagged with the peer's ID.
- Broadcast: a command sent to every open board session, without a reply, excluding the one it came from, so two boards never echo it back and forth.

## Flow

1. When the provider is up, the board sends HELLO with its ID, a random boot ID and a build ID.
2. The session opens when an acceptable hello from the peer arrives. It is answered first and "reached" is published after that, so the peer has this board's hello before anything the listeners send. A client gets an answer to every hello it sends. A board gets an answer only to its first hello, so two boards never answer each other forever.
3. Before the session opens, only HELLO and NO_SESSION pass. Anything else is answered with NO_SESSION plus a hello, so a peer that missed a restart starts over at once.
4. A new boot ID from the peer ends the session first, because the peer restarted. The same boot ID under a different ID ends it without the safety flag, because the peer was only renamed.
5. A session ends when:
   - its provider goes down or is removed
   - the peer sends a new boot ID
   - NO_SESSION arrives
   - it is detached
   - the dead-man runs out
   Calls through the session fail, and "gone" is published. The session then waits, empty, for the next hello.
6. A session that is not open repeats its hello every second. A board session sends NO_SESSION first, so a peer that still holds its side open resets it.
7. A new board ID takes effect one tick after it is saved, so the answer to the write still goes out under the old ID. An identity event is published, and every session says hello with the new ID.

## Dead-man

- Each session has its own dead-man time, or none. Attach sets it, a command can change it, and BYE (the peer leaving on purpose) turns it off. Each new session starts again from the attach settings.
- With a time set: silence ends the session, and pings go out at a third of that time. With the safety flag, the end of the session is a safety event, and the system enters the safe state.
- A board answers every ping with a pong, and a pong with nothing. The two sides may have very different dead-man times, or only one of them has any: each hears the other at the pace of its own pings. A client keeps its session alive with its own pings and does not have to answer.
- A session whose provider is down also ends when the provider's event was lost: every step of the timer reads the provider's state.
- Silence is measured with the clock, not by counting timer steps. When the whole board stalled (a flash write), the frames that came meanwhile get one step to be read before a silence ends anything.
- With no time set, silence ends nothing. A peer that vanishes is noticed only when its calls time out.

## Constraints

- Listeners to reached, gone and left run on whatever context noticed the change. They must drop what they hold for the peer and never block.
