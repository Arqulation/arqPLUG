# Sunplus SPG2xx

Notes from reading MAME 0.289's SPG2xx driver and devices, in our own words. None of it has been
checked against a datasheet or hardware yet. Each fact that the core comes to depend on gets a
source, or an entry in `docs/OPEN.md`.

## The chip

- A system-on-a-chip around Sunplus's µ'nSP, a 16-bit CPU that addresses 16-bit words, not bytes.
  - MAME knows four instruction-set versions: 1.0, 1.1, 1.2 and 2.0.
  - The SPG2xx sets use 1.0 or 1.1.
  - 2.0 is GeneralPlus's GPL16250 family.
- Jakks's boards run it from a 27 MHz crystal.
- The screen is 320 wide and 262 lines a frame, at 60 Hz, with 50 Hz versions for PAL sets.
- There are three versions, by how many sprites they draw: 256 (SPG24x), 128, and 64 (SPG28x).
  Several die markings (QL8041, QL8041C, QU7074, QL8139C, QL8167) are taken as the same chip family.
  Some revisions may scramble the ROM.

## The memory map

The map is in words.

| Words | What |
| --- | --- |
| `0x0000`–`0x27ff` | Work RAM |
| `0x2800`–`0x28ff` | Video registers |
| `0x2900`–`0x29ff` | Line scroll RAM |
| `0x2a00`–`0x2aff` | Horizontal compression RAM (not on every model) |
| `0x2b00`–`0x2bff` | Palette, 256 entries |
| `0x2c00`–`0x2fff` | Sprite RAM |
| `0x3000`–`0x37ff` | Sound: channel registers, phase registers, control |
| `0x3d00`–`0x3dff` | I/O: ports A, B and C, timers, interrupts, ADC, UART, SPI, I2C |
| `0x3e00`–`0x3e03` | System DMA |
| from `0x4000` | External ROM, and on some boards RAM, through the chip's banking |

## Video

- Two scrolling tile layers ("pages"), each with its own address, scroll and attribute registers,
  plus sprites.
- Line scroll and horizontal compression give per-line effects.
- Colour comes from the 256-entry palette.
- The video block raises its own interrupts (vertical blank and a programmable screen position) and
  reads a light gun's position on boards that have one.

## Sound

- A multi-channel sample player (16 channels on SPG2xx) that plays PCM and ADPCM from memory, with
  envelopes and a beat counter that interrupts.
- MAME flags sound as imperfect on most sets, so this part needs the most checking.

## Jakks's boards

- **GameKey Ready**: a key port on the controller takes a GameKey cartridge. Seven software lists
  hold 16 keys.
  - Later boards dropped the port, but games still read it in their test modes.
- **Saves**: many boards keep high scores in a small I2C EEPROM, driven by bit-banging two lines of
  port C. A few use a 93C66 (Microwire) on four lines of port A or B instead: chip select, clock, data
  in and data out. Its writes and erases are self-timed and the game polls data out until one is done.
  The datasheet gives 5 ms as the most a write takes and no typical time; we take 2 ms.
- **Controllers**: pads with analogue sticks on some, and one wheel read through the ADC.
- **Cartridges**: Jakks's "GameKey Ready" units take a key in a slot, and several other units take
  cartridges. With one in, MAME maps the cartridge's ROM over the whole program window, so the base
  unit's own program isn't visible; a GameKey's 24LC04 takes the place of the base unit's I2C EEPROM.
  A cartridge dump is a list of little-endian words, already in the CPU's order.

## Registers, as MAME has them

Word addresses. Unlisted registers read back what was written.

### Interrupt lines

| Line | Source |
| --- | --- |
| FIQ | a sound channel; or the video block when `0x3d2e` (FIQ select) is 0 |
| IRQ0 | video (unless routed to FIQ) |
| IRQ2 | timers A and B |
| IRQ3 | UART, SPI, ADC |
| IRQ4 | sound (the beat counter) |
| IRQ5 | external interrupts |
| IRQ6 | the 1024, 2048 and 4096 Hz ticks |
| IRQ7 | timebases 1 and 2, the 4 Hz tick, key change |

### Video (`0x2800`)

- `0x10`/`0x11`: page 1 X scroll (9 bits) and Y scroll (8 bits); `0x16`/`0x17` for page 2.
- `0x12`/`0x18` attributes: bits 0-1 colour depth (2, 4, 6 or 8 bits a pixel), 2 flip X, 3 flip Y,
  4-5 tile width and 6-7 tile height (8 << n), 8-11 palette bank, 12-13 depth (priority 0-3).
- `0x13`/`0x19` control: bit 0 line map mode, 1 attributes from the register, not the attribute map,
  2 one tile for the whole page, 3 enable, 4 row scroll, 6 vertical compression, 7 high colour
  (line map words are colours), 8 blend.
- `0x14`/`0x1a`: the tile map's address; `0x15`/`0x1b`: the attribute map's (a byte a tile: low
  nibble palette bank, bits 4-5 flips, bit 6 blend).
- `0x20`/`0x21`: each page's graphics, in units of 64 words; `0x22` the sprites'.
- `0x1c`-`0x1e`: vertical compression amount, start line and step.
- `0x2a`: blend level (0-3 for 8, 16, 24 or 32 of 32). `0x30`: fade, subtracted from each 8-bit
  channel. `0x3c`: saturation (0x20 normal).
- `0x36`/`0x37`: the line and dot (in pairs) of the position interrupt. Any line of the frame works,
  the blanking lines too: one game times its frames by line 240. The vertical blank comes first when
  both are due on that line: some programs move the position down a line at a time and count on the
  blank to put it back at the top. `0x38`: the current line.
- `0x3e`/`0x3f`: light gun Y and X.
- `0x42` sprite control: bit 0 enable, bit 1 sprite coordinates from the top left (else from the
  centre, Y up).
- `0x62` interrupt enable, `0x63` status (a write of 1s acknowledges): bit 0 vertical blank, 1 the
  screen position, 2 sprite DMA done.
- `0x70`-`0x72`: sprite DMA source (14 bits), destination in sprite RAM, and length (0 is 1024);
  writing the length runs it.

Pages are 512 by 256 pixels, wrapping. A tile number of 0 is not drawn. Graphics are a bit stream
of words taken high byte first, top bit first. A pixel's colour index is the palette bank times 16,
with its low depth bits cleared, plus the pixel. A palette entry with bit 15 set is transparent; the
rest is RGB555. Each line draws depths 0 to 3, and at each depth page 1, then page 2, then the
sprites. A blended pixel mixes with what is under it.

Sprites are four words each in sprite RAM: tile, X, Y, attributes (as a page's, plus bit 14 blend).

### I/O (`0x3d00`)

- `0x01`-`0x0f`: ports A, B and C, five registers each: data, buffer, direction, attributes, special
  function mask. A data write goes to the buffer. Outputs are the buffer, inverted where a pin is an
  output with its attribute clear; inputs read through.
- `0x10` timebase setup, `0x11` clear. `0x12`-`0x15` timer A (data, control, on, interrupt clear),
  `0x16`-`0x19` timer B. A timer counts up from its preload and interrupts when it wraps. `0x1b`
  reads timer B's count; one game times its logo and a start-up check with it. Timer A's first source can be
  always on (5) and its second TMB1 (3), which MAME leaves stopped; one cartridge's whole program waits on that.
- `0x1c`: the current line.
- `0x20` system control (bit 15 watchdog); `0x21` interrupt enable; `0x22` interrupt status (a
  write of 1s clears): bits 0-1 timebases 1 and 2, 3 the 4 Hz tick, 4-6 1024, 2048 and 4096 Hz,
  7 key change, 8 UART/SPI, 9 and 12 external, 10 timer B, 11 timer A, 13 ADC, 14 SPI.
- `0x23` external memory control (reset 0x0028). `0x24` watchdog clear (0x55aa).
- `0x25`-`0x27` ADC: control, channel enables (a bit each), data. Control bit 0 turns it on, bits 2-3
  set a conversion's length (16 << n cycles), 4-5 pick one of four channels, 9 enables its interrupt
  (status bit 13), 10 converts 8000 times a second, 12 starts a conversion, and 13 reads as ready (a 1
  written while it's set acknowledges the interrupt). Data holds 12 bits, with bit 15 set once a
  conversion lands. Boards wire sticks, dials or touch panels to the channels.
- `0x2b` NTSC/PAL.
- `0x2c`/`0x2d`: two 15-bit random generators, stepped on each read.
- `0x2e` FIQ select. `0x2f`: the CPU's DS, read and written.
- `0x30`-`0x37` UART, `0x40`-`0x45` SPI, `0x50`-`0x55` serial flash, `0x58`-`0x5f` I2C.
- Serial flash: `0x50` setup, `0x51` status. Setup bit 10 starts it, and ours reads ready (status bit
  15) at once. No board found yet needs the data itself.
- I2C: `0x58` command (1 writes a byte, 0x41 reads one), `0x59` status (bit 0 set when done, a 1
  written clears it), `0x5b` device address (bits 1-2 give address bits 8-9), `0x5c` address, `0x5d`
  data out, `0x5e` data in. Some boards wire their save EEPROM here instead of to port pins. We finish
  each byte at once; the real block's timing isn't known.

### System DMA (`0x3e00`)

Source (22 bits over two words), length, destination in the first 16K words. Writing the length
copies at once.

### The screen

320 by 240 shown of 262 lines, 60 Hz. Vertical blank begins at line 240. The CPU runs at 27 MHz.

### Sound (0x3000–0x37ff)

- **Layout.** Channel registers start at `0x3000 + 16×n` and phase registers at `0x3200 + 16×n`,
  for 16 channels. The block's own registers start at `0x3400`.
- **Channel registers.**
  - 0: wave address, low 16 bits.
  - 1: mode. Bits 0–5 hold the wave address's top bits and bits 6–11 the loop address's.
    Bits 12–13 are the tone mode: 0 means the program writes samples, 1 plays once, 2 loops.
    Bit 14 selects 16-bit samples and bit 15 ADPCM.
  - 2: loop address, low 16 bits.
  - 3: volume (bits 0–6) and pan (bits 8–14).
  - 4: envelope step, a sign (bit 7) and a target (bits 8–14).
  - 5: the envelope's level, EDD (bits 0–6), and its count (bits 8–15).
  - 6: count load (bits 0–7), repeat (bit 8) and repeat count (bits 9–15).
  - 7: the envelope address's top bits.
  - 8: envelope address.
  - 9: previous sample. 11: current sample, offset binary.
  - 10: envelope loop offset (bits 0–8) and ramp-down step (bits 9–15).
  - 13: 3.6-bit ADPCM (bit 15).
- **Phase registers.**
  - 0 and 4: the phase, 19 bits. The channel moves on by phase/2^17 samples per output sample.
  - 3: the ramp-down clock.
- **The block's registers.**
  - 0: channel enable. 1: main volume. 2 and 3: FIQ enable and status.
  - 4 and 5: the beat base and beat count. In register 5, bit 15 enables the beat interrupt and
    bit 14 is its status; writing 1 to bit 14 clears it.
  - 6–9: envelope clocks, 4 bits a channel.
  - 10: ramp down. 11: stopped (write 1 to clear): set however a channel stops, by its sample's or envelope's end or by
    being disabled, and it can't start again until it's cleared. 13: control (bit 9 turns off interpolation,
    bits 6–7 set the mix level). 15: channel status (read only).
  - 16 and 17: wave in. 21: manual envelope.
- **Mixing.**
  - The block makes one sample every 384 CPU cycles (70312.5 Hz).
  - Each playing channel steps by its phase. Samples between steps are interpolated linearly,
    scaled by EDD/128, then panned.
  - A word of 0xFFFF (0xFF for 8-bit samples) ends a one-shot or jumps a loop to its loop address.
    3.6-bit ADPCM has its own end mark, and there the word is ordinary data.
    8-bit samples play the low byte first.
  - ADPCM is IMA ADPCM, four bits a sample, low nibble first. A looped ADPCM sample plays on as
    PCM after the jump.
  - 3.6-bit ADPCM starts each block of 8 words with a header word: a shift in bits 0–3 and a
    signed predictor in bits 4–9. Bit 15 is always set. Bit 14 marks the last block, which holds
    2 × (bits 10–13 + 1) samples; the rest of its words are 0xFFFF. That gives the end
    of all 424 one-shot samples checked in one unit's ROM; ten of them also have a full block marked last in the
    middle, with sound and no 0xFFFF after it, and are taken to play on there.
- **Envelopes.**
  - Every 4 to 8192 samples, set by the channel's clock, the count runs down.
  - At zero, EDD moves by the step toward the target. A falling envelope that reaches 0 stops the
    channel.
  - At the target, the next step and load words are read from memory.
- **Ramp down.** EDD falls by the ramp step every 13×4 to 13×8192 samples, until the channel stops.
- **Interrupts.**
  - The beat counter counts samples down from the beat base, then counts down the beat count. At
    zero it raises IRQ4.
  - Each channel with its FIQ enabled raises the FIQ at its sample rate.
