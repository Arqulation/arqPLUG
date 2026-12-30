# The Pollux handheld (src/pollux)

didj: a MagicEyes Pollux (an ARM926EJ-S) with 32 MB of SDRAM, 256 MB of NAND flash and a slot for cartridges, which are NAND
flash too. It runs Linux. No manual of the chip was at hand: what follows is read from what its boot loader, kernel, drivers and
graphics library do with each register, and works for what has been tried (the menus and the five cartridges).

## Memory and start

- SDRAM at 0. The same memory with bit 29 set is seen as a picture 4096 bytes across, in tiles 64 bytes by 32 rows. The 3D unit
  draws into those and reads textures from them, with a texture's rows laid two by two, 4 bytes in turn.
- The registers are at C0000000, the flash's data, command and address at AC000000.
- The chip's own ROM (not in the dump) puts the flash's first page at 0 and starts it.
- The flash has 2048-byte pages with 64 spare. A cartridge is an older kind: 512 and 16, 32 pages to a block. Bit 0 of C0015874
  picks between them. A pin (A18) is low with a cartridge in, and C0019018 bits 10 to 13 say its kind: 7 for a game sold.
- The set's files are used as the reader gave them, with no bytes swapped.
- Pages written are kept apart, up to 8192 of them. They are the save file, and in the save states too.
- The console notes in its second partition that it is on, and removes the note when switched off with its button. If it finds the
  note at power-on it checks its disk, and with the least thing amiss it asks to be connected to a computer and stops. As an
  emulator is mostly just closed, that partition starts as dumped at every power-on.

## Peripherals

| Address | What |
|---|---|
| C0000000 | DMA, eight channels |
| C0000800 | Interrupts: 0 the display, 3 DMA, 4 on the timers, 10 serial, 13 pins, 24 sound, 25 the converter, 32 I2C |
| C0003000 | The display: two layers, in several formats |
| C0005000 | The converter: the battery |
| C0007800 | SPI, to the panel |
| C000D000 | Sound: 16-bit stereo, 32000 a second |
| C000E000 | I2C, to the sound chip |
| C000F000 | Clocks |
| C0016000 | The serial port, where Linux writes its messages. +18: interrupts wanted, bit 4 to send and bit 5 for what comes in, and in bits 0 and 1 which is meant, cleared by writing 1 |
| C001A000 | The 3D unit |

Port C has the buttons, low when pressed: left 0, right 1, up 2, down 3, L 4, R 7, A 8, B 9, menu 10, hint 11, pause 12, light 13,
and power 20 the other way round (L2 here).

## The 3D unit

Commands come from a list in memory. Each vertex goes through a small program in the unit, four values at a time, with a page of
constants. Points and lines aren't drawn yet: nothing tried has used them.

- A palette lies in rows of 8 colours. A texture's place and width count in pairs of bytes whatever its format.
- Texture formats: 0 to 2 are 4 bits with a palette (the first in the high half), 16 to 18 are 8 bits with one, 27 is grey, 30
  alpha, 40 to 42 are 16 bits (5:6:5, 4:4:4:4 and 5:5:5:1, red at the top), 43 grey and alpha.

## Speed

The processor is run at 3 million instructions a frame, fewer than the real one manages. Interpreted, that is some 80% of
the work, so there is a recompiler (jit.c, with backends for 64-bit and 32-bit ARM and x86-64), which more than doubles the speed.
It counts instructions as the interpreter does and gives the same pictures; PLX_JIT=step turns it off. Where the host lets nobody make code, blocks become operations that C runs, which PLX_JIT=0 asks for anywhere.

- Linux gives each program its own address space at the same addresses, so code is kept apart for the kernel and for each of the
  last five programs, told by where their page tables are.
- The kernel changes the domains' rights on its way in and out, so pages last used are kept in four sets, by those rights.
- Whatever writes to memory (the processor, DMA, the 3D unit) drops the code compiled from there.
- Linux empties the TLB at every change of program. What a page's two table entries said is kept with it, and only a page whose
  entries differ is looked up again.
- Nearly all that games draw is flat rectangles of the texture times the vertices' colour, solid or by its opacity. Those rows have
  code of their own in grp3d.c, with the same sums as the general one.
