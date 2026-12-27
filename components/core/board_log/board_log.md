# board_log

A line of text in the board's log, for the author of a driver. A driver has no logging of ESP-IDF, so a package needs nothing of it.

## Logic
- A line longer than its buffer on the stack is cut.
- The log is for the one who writes the driver. What a user has to know is an error or an event.
