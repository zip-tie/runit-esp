# crc

The firmware's CRCs, with the chip's implementation (its ROM) behind them.

## Logic
- CRC-32 (zlib/IEEE): it can continue a running CRC, so data can be checked chunk by chunk. Used by the store (files), the actions' records and the watches' change detection.
- CRC-16 (CCITT, not reflected): of one run of bytes. Used by the framing of a stream.
