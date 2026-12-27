# Units with two ARM7 processors on one chip (`src/titan`)

Sets: `colecofl`, `megadri4a` and `megadri4`. Each runs a software emulator of an
older console on a chip with two ARM7TDMI processors at 102 MHz. All of this was worked
out from what the sets' own programs do; no data sheet was at hand.

## Memory

| Address | What |
| --- | --- |
| 0x00000000 | flash (first processor); the shared SDRAM below 0x00800000 for the second |
| 0x00300000 | NAND data, one byte in each half-word (`megadri4*`) |
| 0x01000000 | flash again on the board with NOR flash; on the NAND boards 64 KB of RAM both processors share, which starts out holding the serial flash's first bytes |
| 0x00A00000 | the second processor's cache tags, cleared at start |
| 0x03000000 | interrupts: +8 mask, +0xC acknowledge, +0x10 number |
| 0x03100000 | a routine in the chip's own ROM; it returns at once here |
| 0x03200000 | mailbox, with memory both share from +0x1000 |
| 0x0340008C | where the second processor's program starts |
| 0x03E00000 | 32 KB of each processor's own RAM |
| 0x04000000 | SDRAM: 2 MB, or 16 MB on the NAND boards |

Bit 31 of an address goes past the cache.

## Registers

- 0x018040C8 counts down at the chip's clock.
- 0x018040E4/EC: a timer. Bit 8 of E4 runs it, the low byte + 1 divides the clock, EC is
  the length. Its end sets bit 19 of 0x018040A8 and raises interrupt 15.
- 0x01804010: the picture's address, 320x240 with 8 bits a pixel; palette at 0x0180C200.
- 0x01808500 bits 10-15 + 1 divide 110,250 Hz into the sound's rate.
- 0x0181C004/0x0181C040: the serial flash port; it can fill memory 64 bytes at a time.
- 0x018084BC: the NAND's command, address and ready lines.
- 0x018084A8, 0x018084AC, 0x018084C0: the two six-button pads. Bit 3 of C0 is the pads'
  select line, and a pad gives Mode, X, Y and Z on its third turn.
- 0x018084C4: `colecofl`'s pad.

## The two NAND dumps

- `megadri4a` was read with its spare bytes in place, 2,112 to a page, and lacks the
  chip's first block. The machine gives a clean bad-block list for that block. Every page
  of its file system passes the program's own checksums.
- `megadri4` has the spare bytes at the end. Its NAND holds a FAT disk, but the only
  serial flash ever read belongs to the other board and looks for that board's file
  system, so it stops at "'menu' not found".

Writes to the NAND aren't kept.

## Left

- `megadri4` needs the serial flash of its own board.
- The second pad has no buttons yet.
- Two interpreters at this clock are slow on small handhelds.
