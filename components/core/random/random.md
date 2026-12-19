# random

The board's random number generator: a platform-neutral wrapper over the chip's hardware RNG (`esp_random`).

## Logic
- `board_random_u32()` returns one 32-bit random word from the platform RNG.
- On the host test harness it delegates to the `esp_random.h` stand-in, so `host_random_seed` / `host_random_push` control it directly.
