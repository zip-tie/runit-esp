# stats_counter

Counters for what happens where nothing can be reported: an ISR, a publisher that may not wait, a queue that is full. Every module's counters are read in one place, with one command.

## Logic
- Whoever sees it happen only counts. What is counted is up to the module: lost items, lost bytes, faults.
- The counter belongs to its module, which keeps it among its own state. The module registers it under a code: its module number and the counter's own number. No list names the counters, so a new one needs no change here.
- A counter is read in two ways that do not disturb each other:
  - Its module takes what is new since its last take and reports it, so many losses make one report with their number. When to report is the module's rule, and taking without reporting forgets the news.
  - The command reads every registered counter: its code and all it has counted since the start.
- The name a user sees stands beside the registration and goes to the app with the descriptors. The board sends codes only.

## Constraints
- Any number of tasks and ISRs may count at once, with no lock. Only one task at a time takes from a counter.
- A count wraps, and it starts from zero with the board. A take is right as long as fewer than 2^32 were counted since the one before.
- The order of the counters is not given, but it is the same in every reading of one firmware.
- The answer is one frame. It gives the number of all the counters, so a reader sees when some did not fit.
- A registered counter counts something that a person looking for a fault would want to see.
