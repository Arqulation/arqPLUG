# Scrambled ROMs

Some boards wire their ROM to the CPU with data or address lines crossed, and a few send data lines
through gates, so the CPU doesn't read the ROM as it was dumped. Notes from MAME 0.289's set inits, in
our own words. `src/scramble.c` holds each as a table: the order the CPU sees the bits in, any XOR, the
flips, and the order of the address lines.

Bits are listed from the CPU's bit 15 down to bit 0, each as the dump's bit it comes from.

| # | Boards | What the CPU reads |
| --- | --- | --- |
| 1 | Lexibook, 2008 on | From word 0x4000 on (the first 16 KiB read as dumped): XOR 0x8A1D, then four flips in order (bit 5 set flips bit 8, bit 6 flips bit 12, bit 14 flips bit 0, bit 7 flips bit 2), then bits 7 12 9 14 4 6 0 10 15 1 3 2 5 13 8 11 |
| 2 | Lexibook and others | Bits 15 13 14 12 7 6 5 4 11 10 9 8 3 1 2 0, then XOR 0xFAFA |
| 3 | Some touch-pad consoles, one 100-in-1 | Bits 11 3 10 2 9 1 8 0 4 12 5 13 6 14 7 15 |
| 4 | One touch-pad console | Data as dumped. Word address lines: the dump's bits 24 down to 0 come from the CPU's 17 19 15 16 23 24 18 22 21 20 4 5 6 7 12 14 13 8 9 11 10 0 1 2 3 |
| 5 | Taikee guitar and drum games | Bits 15 down to 4 as dumped, then 0 1 2 3. Word address lines 9 and 11 crossed |
| 6 | Some Zone boards | Bits 15 13 14 12 7 6 5 4 11 10 9 8 3 1 2 0, then XOR 0xA5A5 |
| 7 | Other Zone boards | Bits 11 10 3 2 4 12 5 13 9 1 8 0 6 7 14 15, then XOR 0xA5A5 |
| 8 | One later My Sports board | XOR 0x4EC4, then bit 1 flips with bit 13, bit 6 with 15, bit 14 with 3 and bit 5 with 8, then bits 15 5 11 3 7 8 14 4 9 0 2 6 13 12 1 10 |
| 9 | One cartoon multi-game board | Data as dumped. Word address lines: the dump's bits 24 down to 0 come from the CPU's 24 23 22 21 16 20 18 17 15 14 13 12 11 10 9 8 19 7 6 5 4 3 2 1 0 |
| 10 | One fitness board | Data as dumped. Word address lines: the dump's bits 23 down to 0 come from the CPU's 23 22 21 19 8 18 17 20 16 15 14 13 12 11 10 9 7 6 5 4 3 2 1 0 |

Each is checked by the games booting and matching MAME's pictures, nothing more. The XORs could be
the chip's own decryption rather than gates on the board; it makes no difference to what the CPU reads.

Not here: boards that also bank their ROM through ports (`PLUG_BOARD_CUSTOM`), and the inits that patch
a game's code to get past a check MAME doesn't emulate. Those games need the hardware the check reads.
