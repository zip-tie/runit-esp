# cmd

The command contract shared by the router, the system modules and the drivers: the frame header, the handler type and the helpers a handler answers with.

## Logic
- Every frame has the same header, on a line and in the data matrix: its kind (request, answer, push, control), its source, a module key and a sequence number.
- A request's key names the module that handles it; its answer echoes the key and the sequence number.
- The source is the board or client that made the frame. It is set once, by the session that first puts the frame on a line, and nobody changes it after. So source and key go end to end, while the sequence number is per link.
- Some sources are local only (the board's own commands, "every peer") and never reach a line.

- A command the board sends itself is built from the op's table, as its handler is: the compiler checks the arguments of both.

## Constraints
- The header is a wire format shared with the app: firmware and app change it together.
