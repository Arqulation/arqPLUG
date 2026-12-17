# Banked ROMs

Some boards carry more ROM than the SPG2xx's 4M-word window and wire port pins to the ROM's address
lines above it. The pins pick a 4M-word bank of the ROM, and the window shows that bank. Notes from
MAME 0.289's drivers, in our own words; `BANKS` in `tools/mksets.py` holds each board's wiring.

A pin set as an output drives its line. A pin set as an input leaves the line to the chip's pull, which
follows the port's data register (GPL162002A guide, section 5.3). On some boards the lines read high
unless driven, which would come from pull-ups on the board: those boards start in their top bank.
Games switch banks from code in the chip's own RAM, since the ROM under the CPU changes.

| Boards | Port | Pins, lowest line first | Notes |
| --- | --- | --- | --- |
| Touch-pad consoles | A | 0 1 2 8 | Pulled up. One variant has pin 15 in place of 8 |
| Pinball and dream games | A | 12 | |
| Train game | B | 1 0 2 3 | |
| Lexibook TV games | B | 0 1 2, or 7, or 7 5 | |
| Wireless sports boards | B | 0 1 2 3 | |

The fourth line on the first touch-pad boards isn't named in MAME's notes: those games only ever pick
banks 0-7 after starting in bank 15. Pin 8 is the one their sister board uses. The wirings are checked
by the games booting and matching MAME's pictures, nothing more; the train game and one of the dream
games don't boot yet for other reasons.

Not in the table yet: the 18-in-1 sports boards (port B pins 0 1, turned around) and the arcade
collections (port B pins 0 1 12 turned around, or 0 1 12 11 2). Their boot code sets the bank pins as
outputs before writing their levels, which would switch the bank under the running code if the pins
drove the lines directly. MAME only lets writes from the chip's RAM switch banks there. Something on
those boards, perhaps a latch, isn't understood yet.
