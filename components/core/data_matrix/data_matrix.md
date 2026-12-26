# data_matrix

The switch of ports: what one port sends goes, unchanged, to the ports linked from it. It knows nothing of what it carries: no roles, no sessions, no format, no queue, no task.

## Logic
- A port is anything a provider's bytes reach: a module (router, streams), a provider, a session. Its owner embeds the port and gives it a name and an input.
- A packet goes on in one part or in two: a short head, then the data where its owner has it. So a stream's header goes in front of data, and a session changes a header, with no copy of the data on the sender's stack; the queue of the line joins the parts. What a line brings in is always in one part, so a module's input reads one.
- A link sends the output of one port to the input of another. A port's output goes to all its links, to one named port (an answer, with no link needed), or to all but one (passing on, never back to the sender).
- Every byte of a provider goes through the matrix, commands too. Nothing routes: links say where output goes, and a port that answers names its target.
- A session is a port linked both ways with its provider, plus one sub-port per module it shows (commands, each stream).
- A stream port passes on what it receives except back to where it came from, so another board's errors reach the app and never return to that board. A session passes another board's stream to a client only, never to a board, so boards linked in a ring do not send it round.
- What one peer asked for (a watch's entries, the VM's telemetry) goes to that peer's session by name, and to the raw outputs linked, which carry the whole stream. The other sessions do not get it, and the asking one needs no link.
- A tunnel is two links between two providers: frames pass whole, so the app opens a session with the board behind.
- A raw provider (an MQTT topic, a BLE characteristic) links with module ports directly, with no session. Commands through it have full access on purpose.

## Flow
- A send is synchronous, on the sender's task. The targets are copied under a short lock, and the inputs are called after it, never under the lock.
- The links are frames of the board's record, replayed at every start after the providers exist.

## Constraints
- A port's input is short, never blocks and copies what it keeps. The one wait allowed is a provider waiting for room on its line, within its driver's bound, unless the sender says no-wait.
- No lifetime tracking: a registered port's memory stays valid forever, because a send in flight may still reach it after it is unregistered.
- Only from tasks, never from an ISR. A packet with no link is dropped silently. The order of targets is not guaranteed.
- Ports that send from their input are linked only with sessions and providers, never with each other, so no chain is a cycle.
