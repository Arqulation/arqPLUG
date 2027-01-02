# Banked ROMs

Some boards carry more ROM than the SPG2xx's 4M-word window and wire port pins to the ROM's address
lines above it. Notes from MAME 0.289's drivers, in our own words; `BANKS` in `tools/mksets.py` holds
each board's lines.

Each line moves the ROM by a power of two of words while it's high. Most move the whole window. Some
move only its upper half, which then shows its own page of the ROM while the lower half stays put.

A pin set as an output drives its line. A pin set as an input leaves the line to the chip's pull, which
follows the port's data register (GPL162002A guide, section 5.3). Some lines read high unless driven,
which would come from pull-ups on the board, and those boards start in a high bank. One board's line is
a flip-flop that changes at each rising edge of its pin. Games switch banks from code in the chip's own
RAM, since the ROM under the CPU changes.

| Boards | Lines (port, pin: words moved) | Notes |
| --- | --- | --- |
| Touch-pad consoles | A0: 4M, A1: 8M, A2: 16M, A8 (one variant A15): 32M | All rest high |
| Pinball and dream games | A12: 4M | |
| Train game | B1: 4M, B0: 8M, B2: 16M, B3: 32M | |
| Lexibook TV games | B0 B1 B2, or B7, or B7 B5, from 4M up | |
| Wireless sports boards | B0 B1 B2 B3, from 4M up | |
| `lx_jg7415` | B0: 4M, B1: 8M and 16M, B2: 32M, B3: 64M | |
| My Sports boards | A10: 2M, A11: 4M, A9 turned around: 8M | All rest high |
| Zone 40-in-1 boards | A0 to A7: 128K up to 16M, A13 flipping: 32M | A5 to A7 and the flip-flop start high |
| Later My Sports boards | A10: 2M, A11: 4M, A9 turned around: 8M | Latched while port A's low byte is zero |
| 18-in-1 sports boards | B0, B1 turned around: 4M, 8M | Latched while running from RAM; rest high |
| Arcade collections | B0 B1 B12 turned around, or B0 B1 B12 B11 B2, from 4M up | Latched while running from RAM; rest high |
| 85-in-1, 100-in-1 and 200-in-1 boards | A10: 8M, A11: 16M, A9: 32M; C12: 2M, C11: 4M | Port C lines page the upper half |
| Three boards with an upper-half page | Port C: one with C0 (rests high) and C1, one with C0 (rests high), C1 and C2, one with C11, 2M each | Upper half only |

The fourth line on the first touch-pad boards isn't named in MAME's notes: those games only ever pick
banks 0-7 after starting in bank 15. Pin 8 is the one their sister board uses. Which lines rest high
comes from the bank each game starts in. The wirings are checked by the games booting and matching
MAME's pictures, nothing more.

Two kinds of board hold their bank in a latch. On the later My Sports boards it follows the pins only
while port A's low byte is driven to zero. On the 18-in-1 sports boards and the arcade collections the
boot code sets the bank pins as outputs before writing their levels, which would switch the bank under
the running code if the pins drove the lines directly, and the other banks hold different code at that
address. Their bank follows the pins only while the CPU runs from its own RAM, as MAME also notes.
What the latch really keys on isn't known; both rules are guesses that fit every game we have.

On the 85-in-1 board the lines keep their last driven level once the game sets their pins as inputs.
It does that with port A while running from the bank it chose, and it rewrites port C every frame to
read the buttons with the upper-half pins as inputs; following the pulls instead would move the ROM
under the running code. MAME also changes these banks only on driven pins.

Not in the table yet:

- One 32-in-1 board that seems to flip a line when a set value is written.
