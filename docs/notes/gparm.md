# GeneralPlus ARM units

The later handhelds and toy laptops run on a GeneralPlus chip with an ARM core. These facts come from the sets' own
code and from the register names in GeneralPlus's published driver headers. Each part's source file says more.

## Picture unit (`0xD0500000`, `video.c`)

- It's the GPL16250's, with a 32-bit word a register: four tile layers and sprites, drawn into a frame buffer at
  `+0x1E8` and shown from the one at `+0x1E0`.
- A layer's format is its own colour mode's. Mode 3 is YUYV whatever the final picture is.
- 16-bit layers in colour mode 1 are RGB565 with a table of rows, whatever their palette number. Mode 2 with palette
  number 5 is 32-bit.
- Sprites in the last colour mode take their format from the palette number: 1 is RGB555, 5 is 32-bit ARGB, 7 is YUYV
  and 11 is ARGB4444.
- There are 512 sprites, and a count of 0 is all of them. The memory past them is free: one program keeps sound there.
- A layer with control bit 0 is one picture without tiles, its rows as wide as the screen, in the palette's colours or
  with bit 7 in 16 bits.
- Sprites turn in 64ths of a full turn. Their zoom is in 32nds up to 32, full size, and in quarters above: 33 is 1.25, 36 is 2, 63 is 8.75.
- YUYV pairs are in memory as V, Y0, U, Y1 in pixel order 3 and scaler format 4.

## JPEG unit (`0xD0700000`, interrupt 23, `jpeg.c`)

- The program reads and writes the file's header itself. The unit does only the scan, with tables the program loads.
- `+0x23C0` is the control: bit 0 compresses, bit 1 decompresses, bits 4-9 are the sampling, bit 12 is YCbCr, bit 13
  makes one YUYV picture for the scaler at the Y address, and bit 14 compresses from YUYV.
- With bit 13 set, the U and V addresses are left at 0. Writing planes then would go over the program.
- `+0x23E4` holds the interrupts: bit 0 compressed, bit 1 decompressed, bit 2 line FIFO full, bit 3 input used up.
- `+0x23F4` is how many bytes compressing made. The program's file writer takes that many, end marker included.
  Whether the real unit writes the marker itself isn't known.
- The sizes read back at `+0x12D8` and `+0x12E0` are rounded up to whole coding units.

## Scaler (`0xD0600000`, interrupt 22, `jpeg.c`)

- Bits 0-3 of the control are the format in, bits 4-7 the format out.
- Formats 6 and 7 cut a YUYV picture into cells 32 or 64 lines high, for sprites. Bits 20-21 (in) and 18-19 (out) are
  the cells' width: 0 is as wide as high, 1 is 8 and 2 is 16.

## Camera (`0xD0500240`, `camera.c`)

- The sensor is an OmniVision OV2643 at `0x60` on the I2C bus on port C, data on pin 1 and the clock on pin 2.
- `airobo` has a GalaxyCore GC6153 at `0x80` instead, on two lines of its own: data on port G pin 15, clock on port H
  pin 6. Its program reads register `0xF0` and goes on only if it is `0x61` (GC6153) or `0xBA` (GC6133).
- Control bit 0 turns the interface on. `+0x278` is the buffer, `+0x284` the width and `+0x288` the height.
- Bit 6 of the picture unit's interrupts comes with each frame.

## Keys and pointers of the laptops and pads (`keypins.c`, `mouse.c`)

The programs work these chips' pins by hand, or through the SPI port; which pins differs by board, and both files have
the wirings in a table.

- An SPI flash that begins `PGps` has the memory's settings in its header, which the boot ROM puts in place: the SDRAM
  controller's registers from `D0200040` on, two to a word from `0x1C` (the low three bits of the first are the size: 0 is
  2 MB, 1 is 8, 2 is 16, 3 is 32), then from `0x28` up to 11 registers and their values, to an address of 0. One first
  stage reads the size back to place its tables, and unpacks its program over them if it finds 2 MB.
- The pin expander has three ports of eight pins. A byte goes out first, bit 7 set to write a register, then the
  register's byte. Registers: 0-2 what the ports drive, 4-6 which pins are outputs, 8-10 which of the rest are pulled
  up (the others are pulled down), 12-14 what the pins read. Numbers 16, 32 and 48 on from
  the first twelve keep only the bits written, set them and turn them round. One program also sets bit 6 of the first byte.
- Laptops drive one row high and read which columns follow it; the pads drive one low. On three laptops the click is a
  key too: pin 15 on row 4. One laptop is switched on by any key, held for about 200 frames.
- The pads' touch panel is such a grid: pins 0 to 5 are six strips across the upright picture, 8 to 15 eight down it,
  and 16 a ninth whose use isn't known.
- Two units have a resistive panel with a controller at `0x90` on port B, the clock on pin 5 and the data on pin 6.
  Register 2 written (`0x64`, then 4) takes a reading, 16 reads 0 when it's done and 17 gives twelve bits each of X, Y,
  Z1, Z2 and two more, in two bytes each. In a read the register's number follows the read address, with no second
  start. Port C's pin 10 and the second interrupt pin (`0xD0100020` bits 1, 5 and 7) are low while it's touched, and the
  interrupt also comes for a reading: a program that never gets one takes the panel as missing.
  The last two values stay the same for one finger. A touch of more than about 15 frames is a hold, not a tap.
- One pad has a Bosch BMA25x motion sensor on the expander's clock and data pins, picked by H6. It's read a byte at a
  time (bit 7 of the first byte set), ten bits an axis from registers 2 to 7, and never set up, so at 2 g. Its races are
  driven by shaking the unit: here the stick, while A is up.
- One laptop has the expander on the SPI port, picked by F5: rows 0 to 7 and 23 driven high, columns 8 to 15.
- One unit's touch panel is part of its key grid: port G's pins 10, 14 and 15 are the thirds across the picture, driven
  low in turn, and port B's 8 to 11 the quarters down it.
- A key grid on the ports is driven high on some units and low on others; a held key joins its two pins.
- One laptop's mouse has its button and wheel on ADC channel 3: with the button up 3900 and more of 4095, down
  between 1250 and 1700, and lower steps in each for where the wheel is. Three readings alike count.
- The sound unit's phase registers are 0x40 apart, like the channels' own (one program's driver shifts the channel by 6).
- One panel on the ADC has X on channel 1 and Y on channel 0, bottom to top.
- The optical mouse takes a register's number in eight pulses, bit 7 set to write, then a byte. Registers: 0 the part
  (0x30), 2 bit 7 set once it has moved (one program wants the value 2 in the low bits), 3 and 4 how far. Most boards
  have it turned half round. Some programs only ask it when port F's pin 5 is low, which is when it has moved.

`fairicam` has nine keys in a grid the program scans itself, C7 to C9 driven high in turn and D11 to D13 read, high for a
held key, and two more low when held on C10 and D8. Its screen looks like a touch panel's but it has none.

## Not done

- A real camera picture: a grey one stands in.
- Progressive JPEG files, and the JPEG unit and scaler running linked.
- The scaler's output FIFO and its RGB1555 output with a transparent colour.
- The camera interface's cut region, blue screen and motion detection.

## Toy laptop with a full keyboard (`TYPING` in `tools/mksets.py`)

- Its keys are nine rows by eight columns on the pin expander: rows on pins I0 to I7 and I23, columns on I8 to I15.
  The program has the position of every key in a table, which gives Space's.
- The computer's keyboard types on it. Tab is the kana and romaji switch, and the left Ctrl is small letters. Shift is
  katakana, and Space turns what was typed into katakana.
- Home, on Start as well, wants holding for a second and a half.
- Pin B12 is the switch between the keyboard and the touch screen.

## Maths unit (`0xF6004000`)

- The programs use only its divider: `+0xA0` by `+0xA4`, the quotient at `+0xAC` and what is left at `+0xB0`.
- `+0xA8` is the format: 4 for a signed quotient with 16 fraction bits, 6 and 7 for whole numbers. That 7 is the
  unsigned one is a guess, and so is the largest number for a division by 0.
- Menus and activities time their animations with it, so without it they wait for good.
- The registers before it hold two matrices and two vectors. No program here uses them, so they do nothing.

## NAND flash with 4096-byte pages

- The boot header's seventh byte is a page's size in kilobytes. A dump with 4096-byte pages has 256 bytes after each.
- `airobo`'s pages are corrected in four chunks of 1024 bytes and 6 more, each with 42 bytes of the 24-bit code, all
  after the 4096 bytes. In the first 6000 pages of its dump 170 had wrong bits, and all of those came right. The first
  1024 are in another format and are left as they are.

## The older boot header (`pdcm2`)

- The first page starts `PGandnandn` and has `0xE5` (the top byte of an ARM instruction) at `0x203`. Newer dumps start
  the same way and don't have it there.
- The chip has 4096-byte pages with 128 bytes after each, and 128 pages to a block. Boot code uses only 2048 bytes of
  a page; its correction code follows at `0x824`.
- `0x14` is the address the code from `0x200` on goes to. That code isn't the program: it only corrects read errors for
  the boot ROM. Running it leads nowhere.
- `0x20` is the block the program starts at (5), and it runs from address 0. Four more copies follow, a block apart.
- The program reaches its SDRAM at `0x20000000` as well as at 0.
- **Saves:** the programs write their progress to their flash. The frontend's save file has the whole SPI flash, the 64
  NAND blocks that can be rewritten, and which block is where. An erased block gives its place back.
- A second SPI port at `0xC0090000` (`+8` data out, `+10` data in) has a motion sensor: select on port B pin 13, ready on
  port G pin 1. Registers 6 to 8 are the pull along each axis, 64 to a g: 6 goes up
  to the right and 7 towards the player. The program takes the sensor for dead until register 6 has changed four times,
  as a real one's last bit always flickers, and the games then ignore it.
- A clock chip like the DS1337 is at I2C address `0xD0`, on port D pins 14 (clock) and 15 (data).
  The clock chips get the time of day from the frontend. `rotom2` wants 99 for the year, its mark of a clock that's set,
  or it warns that the clock was reset.
- The touch panel: port F pin 5 is low while touched, and its fall raises external interrupt 6 (`0xD0100020`, on in
  bits 0 and 1, seen in 6 and 7). A timer then reads across on ADC channel 1 and down on channel 0, in the top ten bits.
  The program's limits are 52 to 917 across and 719 to 99 down, which it takes as 5 and 230 on both.
- Port D pins 3 and 4 are volume up and down, a step each time one is let go alone. They have no button. Pin 12 only
  counts while other keys are held (with pin 2 or 5 it changes between two pages) and in a hidden test.
- The flash's pages of 4096 and 128 have 24 more bytes of data, then eight correctable errors for each 515 bytes, in
  13 bytes of parity like the 2048-byte pages'. The dump has flipped bits on some 11,000 of its 524,288 pages, and one
  of them kept a camera game from ever seeing a touch. One page is beyond repair; the first blocks have no parity.
- A layer without tiles has each row's whole address in its number array; the newer chips' count from the segment.
- The camera interface is the newer chips' too, 640 by 480 here. The scaler makes the layer's picture of each frame.
- Sprite format 3 is RGB565 and 15 is a colour with an opacity. Palette banks are 512 colours apart.

## The unit with its own power switch (`airobo`)

- Port G pin 14 holds the power on. The program lets it go to switch off, after saving to flash. Here the unit then
  starts again with its flash, its settings and its clock as they were.
- `0xC0090000` is a clock on its own supply, reached a register at a time: `+8` takes the register's number in bits 3
  and up, with bit 0 set for a write, `+C` the data, `+0` bit 0 starts it, `+4` is the busy flag, `+10` the data read.
  Registers 0 to 2 are seconds, minutes and hours, 3 and 4 the day count, 8 control, 9 status (written ones clear) and
  10 the enables. That's inferred from this program alone.
- Status bit 4 is the alarm: the program looks at it as it starts, to tell an alarm from the power key.
- Port F pin 8 is the power key, B8 goes right and confirms, B9 goes left and back. The date and time are asked for
  until every page of that is done, and only then does the settings file say so.
- Port B pin 12 is the touch sensor on the robot, low when touched. It does nothing in the menu; while the robot talks,
  a few touches make it react and add to its heart count.
- Port A pin 8 is low with an SD card in, which turns the card's power on through pin 14, and pin 9 is high when the card is
  write protected. Port F pin 9 is low when the battery can be measured, on ADC channel 3: the program averages eight
  readings and compares them with its levels.

## The units with the later chip (`leappawp`, `leapland`)

A Cortex-M4 with its floating point unit in place of the ARM9, most of the same devices, and an HDMI picture of 720 by 405.
There's no documentation for the chip here: all of this is from the two programs.

- Interrupts go through the Cortex's own controller. The clock settings are written through a port of their own.
- The first stage is at NAND block 8 or 16 and goes to `0xC30000` or `0x800000`, by the address in its own vectors.
  Those vectors are how the chip is told apart: ARM9 boards have the same boot header.
- `leapland`'s flash has 12 correctable errors for each 516 bytes, in 20 bytes of parity with the last 4 bits unused.
  The dump has flipped bits, and one of them cuts a resource list short.
- The pad is wireless. The receiver's register `0x50` gives 12-byte packets: the length, the pad's ID (`41 52 51 31`),
  `61 32 7A`, then `7A` until the unit has answered and `70` after, the buttons' low and high byte, a running count and a
  check byte. Port D (`0xC0000060`) says a packet is there on bit 14, or bit 9 on `leapland`.
- Buttons: select `1`, up `2`, right `4`, left `8`, down `10`, B `20`, A `40`, X `80`, start `100`.
- Sound channel register `0x0E` holds the address's high bits, 0-5 for the sample and 6-11 for its loop. `0x0F`, where
  the earlier chip has them, is written 0.
- The palette has one colour to a word, 256 to a bank. Its memory is 8 KB seen through 4 KB at `0x1000`: register `0xE8`
  bit 2 picks the half. What uses the second half isn't known. Both programs leave it empty.
- 32-bit pixels have blue first. Sprite formats 3 and 15 are as `pdcm2`'s.
- The programs never wait for an interrupt: both run all 1.6 million instructions of every frame, so the CPU is most of the
  work. It has a recompiler on 64-bit ARM and x86-64 (`cmjit.c`); other hosts interpret. `GPARM_JIT=0` turns it off, and
  `GPARM_JITLOG=1` lists what it leaves to the interpreter, by the instructions' first halfword.
- The ARM926's recompiler and block interpreter are the Pollux's (`src/pollux/jit.c` and its backends), compiled a second time
  for this machine (`src/gparm/a9/machine.h` has the names, `a9jit.inc` what they ask of it). Registers of the
  chip are left to the interpreter, which brings the clocks up to that instruction first, but for the timers' counts, worked out
  for the instruction that reads them (programs wait on one, reading it 50,000 times a frame), and most of the picture unit's.
  Not the interrupts raised (`D0100028`): a timer's comes back when the clocks are next brought up. `GPARM_JIT=0` is the block interpreter here and
  `GPARM_JIT=step` the plain one: all three give the same pictures and sound.
- The CPU runs up to the next thing that can happen: a sound sample, a timer, the picture's end (`cmQuiet`). The other
  counters catch up before each device access (`cmCatchUp`), so results are as if everything went 32 instructions at a time.
- Anything else that writes SDRAM has to say so (`gpArmWrote`), or compiled code from there would be out of date.
