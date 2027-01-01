# The Beena (Sega Toys' 9H0-0008)

An educational console: a tablet with a pen, two direction pads and two red buttons, and cartridges that are books. The
memory map, the picture and the sensors are as MAME's driver describes them. What follows is what that leaves out or what
we found ourselves, from the BIOS, the cartridges and the chip's sound ROM.

## The chip

- A big-endian ARM7TDMI at about 81 MHz. We count two clocks an instruction.
- Loads from odd addresses turn the word round, as the ARM7 does. Some cartridges keep their maps at odd addresses and
  the flag that says a map is packed only shows that way: without it their backgrounds are missing.
- `0x50000000` is an interrupt controller (MAME has it as unknown memory). `+4` is what's waiting, cleared by writing
  ones: bit 1 the sound queue's (an FIQ), bit 2 the frame's (an IRQ). `+8` enables them. We ask for more sound when the
  queue is below half, `0x100`; where the chip does isn't known.
- The saves are a 24C16's, by hand: `0x500300C0` bit 0 the clock and bit 1 the data, read back at `0x500300BC`.
- A sprite's place counts from 128 left of and above the picture, in the narrow mode too. Its priority byte is 0 to be
  drawn before the layers' raised tiles, more to be over everything.

## The music

The chip plays MIDI by itself. MAME doesn't emulate it; its registers are at `0x70000000`:

| Register | |
| --- | --- |
| `+0` | status: bit 1 the queue is full, 2 there is still something to play, 6 busy, 10 ready |
| `+4` | control: bit 0 hold, 1 play, 2 clear; 5 stops every note |
| `+8` | four bytes of a MIDI track, as in a file, times and all |
| `+C` | one event now: status, then its two bytes, from the top |
| `+18` | ticks a quarter note |
| `+1C` | `0x10`, probably how many channels |

A tempo event in the track (`FF 51`) counts. The queue's true size isn't known, ours is 128 bytes.

The sound ROM (32 KB, seen by its own pointers at `0x8000`) has the synthesizer's program in its first 3 KB, which we
don't run, and then its tables:

- Instruments: 51 pointers at `0xDD4`. The first 16 are what each channel starts with, the tenth the drums.
- An instrument is its program number, how many zones it has and a pointer for each.
- A zone is 20 bytes: its highest key, the key it was recorded at, start, loop length and length, its tuning (a float),
  pointers to its envelope and vibrato, and its release (a float).
- An envelope is its first level and then steps: until when, added or multiplied, by how much, each sample. A vibrato is
  a wait, how many samples a step and sixteen slopes.
- Samples are signed bytes. Everything runs at 22,050 Hz: two zones' tunings give their recorded keys at that rate.

How loud the music is beside the speech, and what the chip does with pan and reverb, are by ear.

## The book

- A byte a page says whether it is open, at `0x5002002C` and `+30`.
- The pen over the book is the pen further down: its second range of Y. What it senses ends inside the pages' edges.
  Measured by tapping a whole spread of `10masu` and comparing what answered with the page scans, as parts of the spread:
  sensed X = 1.09 X - 0.056, sensed Y = 1.18 Y - 0.117. MAME stretches the range over the whole page instead, so there a
  tap has to be off the drawing.
- MAME's software lists have most cartridges' pages, scanned: the cover first, then the left and the right page of each
  opening. We read them from the cartridge's archive, a pair at a time and made smaller on the way in.

## The card readers

`anpaabc`, `denshaca` and `tvochken` came with one, and MAME's lists have each card's code and picture. A card's stripes
are read at `0x5003000C`: bit 5 is the stripe and bit 6 turns over as they go by; bits 3 and 4 are always set. A code is
12 bits, with gaps between its stripes, or `tvochken`'s 16 without. How many reads a stripe lasts is MAME's choice (32, or
5 for `anpaabc`), since a real card goes as fast as the hand.

## Not done

- The second pen, and what else went on the expansion port (`0x5003000C`) than card readers.
- The car unit's wheel at its limit is Down; whether that is what the input means isn't known.
- The clock runs by frames from the time of day it was loaded at; the console's keeps going while it is off.
