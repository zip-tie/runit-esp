# sys_actions

The store of everything the board keeps as commands. A record is a list of router frames kept in NVS under a 32-bit ID, and it can be replayed through the router.

## Logic

- The class in the ID tells the kinds of record apart: user actions, settings of system modules, install and default commands of devices, the project and the board profile. System IDs are fixed. The client picks all other IDs.
- Settings are records too. A module's write applies a value live and stores nothing. Persistence means the app stores that write frame as a record.
- Nothing replays by itself. A record runs only when a client, the VM or a module calls RUN. After a reset the board is in its default state.
- Every record is stored with the firmware version that wrote it. A record from another version is never run, but it can still be read, so the app can see what the board holds. INFO says whether the record runs on this firmware. The version is bumped by hand when a stored frame changes its meaning.
- Onboard actions (resume, suspend or reset all devices, restart the board) are written again at every boot, and only if they differ.

## Flow

1. Write: BEGIN opens a draft in RAM. WRITE appends at the expected offset. COMMIT checks the length, the CRC and the framing, then stores the whole record in a single write. ABORT drops the draft.
2. Read: the client reads by offset up to the length from INFO and checks the image against the CRC from INFO.
3. Run: frames are routed in order and their answers are dropped. A failure is wrapped with the record ID and the step number. RUN stops at the first failure. RUN_ALL runs every frame, reports each failure and returns the first one.
   Both end when the board enters the safe state during the run, so a STOP while a project starts also stops the start. A record started in the safe state does run (an action of the device policy); the registry refuses what is not allowed there.
4. Firmware code can store a whole record without a draft. It writes nothing if the image is unchanged, which avoids flash wear.

## Constraints

- There is one draft at a time, owned by the peer whose BEGIN opened it. Only that owner can WRITE, COMMIT or ABORT it. A new BEGIN from anyone replaces the draft, so a dropped link blocks nobody, and two writers never mix their images into one record.
- A record is written whole or not at all. A write that is cut off leaves the old record.
- Records run only on a router task. Other callers queue a RUN instead, so a replay never interleaves with live commands, but an urgent STOP still goes ahead of it.
- A RUN inside a record nests, up to a depth limit, so a record that runs itself stops. A program can be a record made of RUN frames, and the firmware orders nothing itself.
- The store checks framing only, not content. A frame the router cannot take fails at its step.
- All classes share one size limit.
- REMOVE_ALL also drops an open draft.
- A project's consistency comes from the order in which the app writes, not from a transaction here.
- Every record is stored with the firmware version. A record from another firmware is not run, so old commands are never replayed with new meanings, but it can still be read.
