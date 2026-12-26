# sys_watch

Watches: read commands that run periodically on this board, with their answers pushed out of the watch port. The module also holds cached reads, which are watches this board keeps on other boards.

## Logic

- A watch belongs to the peer that added it (its owner) and has an owner-local ID. Adding an existing (owner, ID) pair replaces that watch, and a read of the old one still in flight is dropped.
- A watch's read runs as this board's own command, so what its owner may not read is refused when the watch is added, by a check another module sets (remote devices: a board may not watch an alias).
- Triggers:
  - periodic: send every answer
  - on change: send when the answer's CRC changes, after an error, or after a maximum silence
- A watch is removed when its owner removes it, when the owner's session ends, or by itself when its answer is too long for an entry. A watch whose owner has no session (MQTT) stays until it is removed.
- An entry carries the owner, the watch ID, a status and either the answer or an error record. It goes to its owner's session, and to every raw output linked (the raw telemetry), which carries the entries of all owners and where each listener keeps its own. An owner whose session does not show the watch stream hears its entries only there.
- Of the entries that other boards send to this one, the low watch IDs belong to its cached reads. The higher ones belong to watches a client added through this board, and they are passed on to the clients and the raw outputs. An entry for another owner is dropped.
- An error that stays is sent like a value that stays: once, then again after each maximum silence. A watch with no maximum silence sends it once, and the next error waits until an OK entry has been sent.

## Flow

1. A board timer starts the reads that are due by injecting them into the router. A read the router queue refuses is tried again on the next tick.
2. The entry is sent from the read's answer callback on the task that ran the read, so a module's commands and entries keep their order on the link. An entry the line does not take is lost and counted as sent.

## Cached reads

1. The first read of a remote value adds an on-change watch on that board and answers "no value yet". While the watch is being added, the add is repeated once a period.
2. Entries are accepted only once the add has been confirmed, so leftovers of an earlier watch with the same ID are ignored.
3. A read of an active slot returns the kept entry: its value, or its error wrapped as remote.
4. The owner checks that entries keep arriving. With nothing new for three periods, the watch is added again and reads answer "stale" (or "no value"), so a lost watch is never served as fresh.
5. After a write to that device, its cached reads are re-added. The confirmation comes after the write's answer, so every value taken from then on was read after the write. Until the first one arrives, about two calls over the link, reads answer the value from before the write, if it is not too old. An error from before the write is dropped ("no value yet").
6. If the peer is gone, the slot goes back to adding. A slot that has not been read for a while is freed. Its remote watch is removed when an add went out for it, answered or not.

## Constraints

- The board that runs the watch never checks that its entries arrive. The receiver detects losses.
- A value too large for an entry is an error, never an old value.
