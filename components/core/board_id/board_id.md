# board_id

The board's identity: its id in the project, its name, a boot id and a build id.

## Logic
- Id and name are one stored value, written whole: a cut-off save keeps the old pair. Missing or invalid: the defaults.
- The boot id is random per boot and never 0: a peer that sees a new one knows the board restarted, and 0 can say "none".
- The build id comes from the firmware image: two boards with the same one run the same build.
- The name lives only here; Bluetooth takes it from here.

## Flow
1. At boot, after the store is ready and before anyone reads the identity, it is loaded.
2. A new id and name are saved but not used yet.
3. The sessions apply it one tick later, so the reply to the command still leaves under the old id. Then they tell the peers. No restart.

## Constraints
- The board does not check that names are unique in a project: the app does.
- The id and the name are one stored value, saved together, so a cut-off save never leaves them apart.
- Bluetooth takes the name from here and keeps none of its own.
- The name is not an address: two boards may have the same one, so nothing that must be unique is made from it.
- A saved id and name take effect a tick after the answer, so the answer still leaves under the old id.
