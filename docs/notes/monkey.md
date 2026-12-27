# The ARM9 units built round a Game Boy Advance's registers

Seven sets run on an ARM9 chip whose makers gave it a Game Boy Advance's memory map and registers and more of its
own. No document for it was found: all of this comes from the sets' own programs. The code is in `src/monkey`.

## Memory

- NOR flash at `0x08000000`, 16 bits wide. Its waits matter: one program times its pads by how long its start-up takes.
- One board's 64 MB flash is two halves with a port line (`0x10000107` bit 0) choosing. It starts in the upper half,
  and the programs it unpacks for its games are in the lower.
- SDRAM at `0x18000000`, 16 MB, or 32 MB on that board. The picture's memory is at `0x06000000`, 64 KB of RAM at
  `0x03000000` and another 64 KB at 0.
- The CPU has CP15: the MMU's sections and pages are used, the caches are not modelled.
- The interrupt vectors are at 0 once a program has written its own there. The handheld's program writes none: it
  expects the chip's own routine, which jumps to the address at `0x03007FFC` as a Game Boy Advance's does. The one
  here is written for this emulator.

## Picture

- `0x05000830` bits 0-1 are the format: 1 is BGR555, 3 is 8 bits through the palette (four bytes an entry), 0 and 2
  are YCbCr 4:2:2 in the order Cb, Y, Cr, Y.
- With an LCD, `0x0500084C` and `0x0500084D` give its size, in eights across and fours down, less one.

## Interrupts

- The registers are at a Game Boy Advance's addresses (`0x04000200`, `202`, `208`), but only the handheld's program
  uses its bit numbers. The others leave out the line counter and the serial port: timers are bits 2-5, and DMA 1
  is bit 7.

## Sound

- Four registers from `0x10000604` take the DAC's samples, two a side, 24 bits each.
- Other programs use a Game Boy Advance's two byte channels, fed by DMA 1 and 2 at a timer's pace, with an interrupt
  after every 16 bytes.

## Serial port

- `0x10000520` sends a byte and `0x10000524` bit 0 is set while it goes. The programs print their start-up messages
  there. One program polls its pads over the first half-second and takes what it sees as held buttons, so a port that
  sent at once put it in its factory test.

## Buttons

Each unit has its own (`units` in `src/plug.c`):

- two pads of 16 buttons, scanned four at a time with a clock line on `0x10000104` bit 7 and read at `0x10000105`;
- a Mega Drive's six-button pads on `0x10000100` and `101`;
- a NES's pads on `0x10000101`: latch bit 3, clock bit 0, data bits 6 and 4;
- one port line a button on `0x10000102` to `107`;
- a handheld's own buttons, in a Game Boy Advance's order, at `0x04000130`.

A port line given a 1 floats high and can be read; one given a 0 is pulled low. Programs write ones to the lines they
are about to read, and drive a pad's clock without making its line an output (two bits a line from `0x10000110`).

## Guesses

- The speed: some 240 MHz, five instructions for each of the timers' clocks, eight more for a read of the flash and
  three for a write to the SDRAM. The serial port is taken to run at 115,200 bits a second.
