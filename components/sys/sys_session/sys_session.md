# sys_session

Sessions: the board's peers. A session is the peer behind a framed provider (a board or a client), known from its hello and open once each side has the other's. It is a set of data matrix ports: the session port, linked both ways with the provider, plus one sub-port for each module it exposes.

## Logic

- No routing, no task, no queue. A frame goes out through the sub-port of its module, and the links decide where it goes. Incoming work runs on the sender's task. Timeouts run on a safety timer, which no slow timer callback delays.
- IDs:
  - A board ID is the board's place in the project. It is set by the app and kept in NVS, and it is not the board's identity, so a swapped board takes over the same place.
  - "No ID yet" is allowed on any number of sessions.
  - Clients pick IDs from their own range.
  - No two open sessions may have the same ID, and nobody may claim this board's own ID. A refused peer gets no answer. Two apps with one ID are two programs on one board, not a mistake in the project, so they have an error of their own.
- Attach turns a framed provider into a session with its sub-ports:
  - the router sub-port for commands
  - one sub-port per stream module for PUSH frames
  The same attach repeated is a no-op, because a stored record runs at every start. A different attach on the same provider is refused.
- Boards are equal: attach does not say who the peer is, and there is no board above or below another. The ID in the peer's hello says whether it is a board or a client, and that decides which sub-ports it has:
  - a client: the ones listed in the attach. With none listed, only a board can use the session.
  - a board: the ones of one table, the same for every board. Every session has them and their links from the start, so two boards attached to each other are fully wired without further commands.
  A session can serve a board and later a client. A sub-port the present peer does not have is closed both ways, and its links stay.
- The list of the sessions names the modules of the attach only. The boards' ones are the same on every session.
- A session lasts until DETACH. Provider down, provider removed or provider re-created only end the open session, and attach, sub-ports and dead-man all stay.
- Outgoing frames are sent only on an open session. A frame with no source is stamped with this board's ID.
- A PUSH of another board that this board passes on keeps its source and goes to clients only, never to a board. A board's streams are therefore heard one hop away, and boards linked in a ring do not send them round.
- PUSH frames are sent no-wait using spare room only, so telemetry never takes the room that answers or control frames need. Each PUSH gets a sequence number, counted separately for normal and urgent frames. The receiver detects gaps.
- An incoming frame whose source is not the peer is dropped.
- Forward: a client's command for another board goes on over this board's session with it, and the answer comes back raw. A board's one is refused: a command goes one board far.
- Broadcast: a command sent to every open board session, without a reply, excluding the one it came from, so two boards never echo it back and forth.

## Flow

The rules are the same on both sides, whoever they are: two boards, or a board and a client.

1. When the provider is up, the board sends HELLO: its ID, a random boot ID, a build ID, the boot ID of the peer's hello it has (0: none) and whether the session is open here.
2. A hello of the peer that does not name this board's boot ID makes the session half open: the peer is known, but it may not have heard this board. A hello that names it opens the session. Three hellos are enough to open both sides.
3. A hello is answered unless the session is open on both sides, so whichever hello is lost, the next one brings it back, and two sides never answer each other forever. A side that opens answers first and publishes "reached" after that, so the peer has the hello before anything the listeners send.
4. Until the session is open, only hellos pass. Anything else is answered with a hello, and the peer's answer to it opens this side.
5. The peer's hello ends the open session first, when it shows that the peer's side of it is gone:
   - a new boot ID: the peer restarted
   - this board's boot ID not named: the peer ended its side (its dead-man ran out, it attached again)
   The same boot ID under a different ID ends it without the safety flag, because the peer was only renamed.
6. A peer that is open in a session this side has lost gets a hello that names nobody. It ends its side, and both open a new one: neither goes on counting on what the other dropped.
7. A session also ends when:
   - its provider goes down or is removed
   - NO_SESSION arrives: the peer leaves, and it is not answered
   - it is detached: a hello of the peer that is still on its way then opens nothing
   - the dead-man runs out
   Calls through the session fail, and "gone" is published. A half-open session that ends publishes nothing, so a lost hello never enters the safe state.
8. A session that is not open repeats its hello every second, with what it has of the peer.
   Each opening has a number, counted over all sessions, in the list of the sessions. A client that reaches a board through this one sees by it that the two boards started over, and asks again for what that board kept for it (its watches).
9. A new board ID takes effect one tick after it is saved, so the answer to the write still goes out under the old ID. An identity event is published, and every session says hello with the new ID.

## Dead-man

- Each session has its own dead-man time, or none. Attach sets it, a command can change it, and BYE (the peer leaving on purpose) turns it off. Each new session starts again from the attach settings.
- With a time set: silence ends the session, and pings go out at a third of that time. With the safety flag, the end of the session is a safety event, and the system enters the safe state.
- A board answers every ping with a pong, and a pong with nothing. The two sides may have very different dead-man times, or only one of them has any: each hears the other at the pace of its own pings. A client keeps its session alive with its own pings and does not have to answer.
- A session whose provider is down also ends when the provider's event was lost: every step of the timer reads the provider's state.
- Silence is measured with the clock, not by counting timer steps. When the whole board stalled (a flash write), the frames that came meanwhile get one step to be read before a silence ends anything.
- With no time set, silence ends nothing. A peer that vanishes is noticed only when its calls time out.

## Constraints

- Frames of one line stay in order. Hellos go out one at a time, because one that is older than the last would tell the peer that this side lost the session.
- Listeners to reached, gone and left run on whatever context noticed the change. They must drop what they hold for the peer and never block.
