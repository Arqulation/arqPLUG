# Pads and remotes behind a receiver

These µ'nSP units don't wire their buttons to the ports. What is here comes from MAME 0.289's behaviour and the
games' own code.

## Two pads, a button at a time on port A

`wirels60`, `zone60`, `zone100`, `zone40`, `zonemini`, `itvg49`, `react`, `lx_jg7410` and `lx_jg7415`
(`PLUG_CHIP_SHIFTED`). The console drives pins 8 and 9:

| Pin 9 | Pin 8 | |
|---|---|---|
| 1 | 1 | rest: the count starts again |
| 1 | 0 | the next button |
| 0 | either | that button is on the pads' lines, low when it's down |

The order is A, B, menu, start, up, down, left, right. The first pad's line is pin 10. The second's is pin 11, or 12 on
the boards with the larger ROMs; nothing is connected to it here. The larger boards also keep their ROM bank on pins
0 to 7 and 13.

Pin 13 flips the ROM's upper half in and out each time it rises, and the menus leave it undriven until they start a game.
It rests low, so the first rise counts. `itvg49` is the one with a ROM large enough to tell: it started the wrong games.

## A guitar's buttons the same way

`shredmjr` (`PLUG_CHIP_STRUMMED`), from MAME: pin 8 rising starts at the first button, pin 9 rising goes to the next,
and pin 10 is low while that one is held. The order is strum down, strum up, whammy bar, yellow, green, red, blue, pink,
on the same buttons here as the guitar with a wire each (`taikeegr`).

## A remote on the UART

`vii` and its cartridges (`PLUG_CHIP_REMOTE`). The receiver sends eight bytes at 3600 baud, and the program has set the
UART's FIFO to interrupt when all eight are in:

| Byte | |
|---|---|
| 0 | buttons: up, down, left, right, A, B, C, D from bit 0 |
| 1, 2, 3 | tilt in X, Y and Z, the low eight bits of ten, signed |
| 4 | 0 |
| 5 | the tilts' top bits: X in 0-1, Y in 2-3, Z in 4-5 |
| 6, 7 | 0xFF, 0 |

The program sets the speed with one 16-bit write to `0x3D33`. The interrupt's routine then sends a packet back with a sum at its end, and waits after each byte for the status
register's bit 1, which says it has gone. Without it the routine never ends. C and D are X and Y here, the stick is the
tilt in X and Y, and Z stays 0.

## A radio with 16-bit registers

`jak_umdf` (GPL16250, `gpl.c`'s `wave` functions), from its program. The radio is on the SPI port, picked by B11 low, and
its packet line is B8. A command byte is the register, with bit 7 set to read it, then the value's two bytes, high first.

| Register | |
|---|---|
| 3 | bit 12: its clock runs |
| 7 | the channel in the low bits; bit 8 sends the packet, bit 7 listens, neither rests. B8 rises once it has sent or received |
| 0x40 | in step, and no error in the packet |
| 0x50 | the packet's bytes, going in or coming out |
| 0x52 | starts the packet again |

Between sending and listening the program writes register 7 once with neither bit, so a reply has to outlast that.

A packet is the number of bytes that follow, the remote's number in two bytes, low first, and a kind: 8 pairs, 10 comes
back, 16 asks, 20 asks again and 36 sends six words of trim. While it pairs the program tries one channel after another.
The remote answers with the kind it got; to 16 and 20 it adds its buttons, low when pressed, and six signed words, low
byte first. The program adds up the first three, scaled, as tilt. What the other three are isn't known, so they stay 0.

## A receiver that passes on a code

`vbaby` and `tiviboo` (GPL16250, `codeLine`). The receiver's line is B8, which the program samples at 32768/6 Hz: low for
3 samples, then 16 bits, the top one first, each high for 3 samples for a 1 or 7 for a 0 and low for 3, and the last low
for 12. Bit 14 makes the even bits up to 12 come out even, and bit 15 the odd ones. It comes on each change and every 15
frames while a button is held.

Of the other fourteen bits, 5 and 9 open the triangle's game, 7 the square's and 8 the circle's, which is the cartridge.
6 and 10 move between the shapes, and look the same from the menu. 0 to 4 and 11 did nothing there.
