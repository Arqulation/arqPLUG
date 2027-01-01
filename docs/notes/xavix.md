# SSD Company XaviX (original, SSD 97 / SSD 98)

Notes from reading MAME 0.289's XaviX driver and CPU core, in our own words. They describe
behaviour only; nothing here is MAME's code or its names. No datasheet has turned up, so none of
this is checked against hardware. MAME marks 65 of the 104 original-XaviX sets as not working, and
it fills many gaps with guesses and per-board fixes. Anything MAME itself flags as a guess, unknown
or a hack is marked **(uncertain)**.

Die markings MAME lists for this generation: SSD 97 PA7270-107, SSD 98 PA7351-107 and SSD 98
PL7351-181. The later chips are covered briefly at the end of each section:

- **XaviX 2000** (SSD 2000): more opcodes, the same video.
- **XaviX 2002 / SuperXaviX** (SSD 2002): the 2000's opcodes plus extra video (a bitmap layer,
  wider segment registers, double horizontal resolution, a plotter, extra I/O). MAME runs it at
  twice the clock.

## The chip at a glance

- A 6502 with two extra opcodes (a far call and a far return), a code bank and a data bank that
  give 24-bit addressing, and interrupt vectors in registers.
- 16 KB of internal RAM. On some boards the top 4 KB is battery-backed.
- Two tile layers and 256 sprites, drawn from ROM through a bitstream with 1 to 8 bits per pixel.
  The 256-entry palette is stored as hue, saturation and lightness, not RGB.
- Two DMA engines, one general and one for sprite RAM.
- A 16-voice sample player with envelopes and four tempo timers.
- A multiplier and a barrel shifter, one 8-bit timer, two 8-bit I/O ports, an 8-channel ADC and
  four analog/mouse ports.
- Clock: the NTSC colour crystal, 21.477272 MHz, which MAME feeds straight to the CPU. One board
  runs off 3.579545 MHz (the same divided by 6), so some boards must multiply it. MAME doesn't know
  the PAL clock **(uncertain)**.

---

## 1. CPU

### What stays stock

The core is an NMOS 6502. MAME keeps the NMOS undocumented opcodes (SLO, RLA, SRE, RRA, SAX,
LAX, DCP, ISB, ANC, ASR/ALR, ARR, ANE, LXA, SBX, LAS, SHA, SHX, SHY, SHS), the multi-byte NOPs
and the KIL/JAM opcodes, all in their usual slots. Nothing shows the chip really has them; MAME
just doesn't remove them **(uncertain)**. Flags, BCD in ADC/SBC (NMOS behaviour: N, V and Z come
from the binary result), the JMP (ind) page-wrap bug and the NMI-during-BRK case all follow
MAME's stock NMOS core. Nothing in the XaviX code changes decimal mode, so treat it as an NMOS
6502 **(not verified)**.

Normal opcodes keep their NMOS cycle counts.

### Extra opcodes (original XaviX)

| Opcode | Bytes | Meaning | Cycles (MAME) |
| --- | --- | --- | --- |
| `22 bb ll hh` | 4 | **Far call** (CALLF). Push the current code bank, then the return address, then jump to `hh:ll` and set the code bank to `bb`. | 9 |
| `80` | 1 | **Far return** (RETF). Pull the return address, then the code bank, and continue. | 7 |

- On a stock NMOS 6502, `22` is a KIL and `80` is a two-byte NOP. Every other slot is unchanged.
  MAME's driver header says these two are probably the only new opcodes on this generation.
- Operand order for CALLF: the bank byte comes first, then the address low byte, then the high
  byte.
- CALLF pushes the address of its own last byte (the `hh` byte), the same way JSR does.
  RETF adds 1 after pulling it, the same way RTS does.
- Cycle detail, in MAME's model:
  - CALLF: a dummy stack read, the bank push, three operand reads and two address pushes make
    8 accesses, and MAME counts one more for a dummy stack read that it has commented out. The
    real count is 8 or 9 **(uncertain)**.
  - RETF: a dummy opcode read, a dummy stack read, PCL, PCH, the bank pull and a dummy read at PC
    make 7.
- A far JMP (`5c bb ll hh`, which sets the code bank and jumps) exists only on the XaviX 2000 and
  later.

### Where the extra bank byte goes (uncertain)

MAME's model for the original XaviX keeps the code-bank byte that CALLF, BRK and interrupts push
in a **separate 256-byte hidden stack**. Programs can't see it. Its pointer starts at `0xff`; a
push stores at the pointer and then decrements it, and a pull increments and then reads. The
16-bit return address and P still go on the normal stack at `0x0100`–`0x01ff`.

MAME admits this is a workaround: two boards crash if the bank byte goes on the normal stack, and
"the stack format is just incorrect" is listed as a possible real cause. On the XaviX 2000/2002,
MAME pushes the bank byte onto the normal stack instead, above the return address, because a
SuperXaviX program edits the stack directly and expects it there. Build both models and keep the
hidden stack as the default for the original chip.

### The code bank and data bank

The CPU puts out 24-bit addresses. The bank registers sit at zero-page addresses `0xfe` and
`0xff`. These two bytes are not RAM: reading or writing them through zero-page addressing (or
through absolute `$00fe`/`$00ff` when the data bank is below `0x80`) reaches the registers.

| ZP address | Register | Set by |
| --- | --- | --- |
| `0x00fe` | Code bank: bits 23-16 of every opcode and operand fetch | CALLF, RETF, RTI, interrupts (forced to 0), or a plain write |
| `0x00ff` | Data bank: bits 23-16 of ordinary data reads and writes | Plain writes only; interrupts don't save or change it, so handlers that use it must save it themselves |

Writing `0xfe` changes where the next opcode comes from straight away. Code running in low RAM uses
this to jump into another ROM bank. Both banks are 0 after reset.

**Opcode and operand fetches** (`code bank : PC`):

- Code bank below `0x80` and PC below `0x8000`: the low bus (internal RAM and registers). Code can
  run from RAM; most interrupt code does.
- Code bank below `0x80` and PC `0x8000` or above: ROM at linear offset `(bank << 16) | PC`,
  masked to the ROM size.
- Code bank `0x80` or above: always ROM, at offset `((bank << 16) | PC) & 0x7fffff`, even for PC
  below `0x8000`. This is the only way to run code from the lower 32 KB of each 64 KB ROM bank.
  Two boards confirm that code in these banks sees only ROM.

**Data reads and writes through absolute or indexed addressing, or through the final address of
an indirect mode** (`data bank : address`):

- Data bank below `0x80` and address below `0x8000`: the low bus. Addresses `0xfe`/`0xff` reach
  the bank registers.
- Data bank below `0x80` and address `0x8000` or above: the external bus at
  `(bank << 16) | address`.
- Data bank `0x80` or above: the external bus at `((bank << 16) | address) & 0x7fffff` for every
  address, including below `0x8000`. With such a data bank, absolute addressing **cannot** reach
  RAM or I/O; only zero page and the stack still can (see below).

**Zero page and stack always reach the low bus, whatever the data bank:**

- Zero-page modes (`zp`, `zp,X`, `zp,Y`) and the RMW forms of them always use low-bus `0x00`–`0xff`
  (`0xfe`/`0xff` being the bank registers). The address wraps within page zero.
- `(zp,X)` and `(zp),Y` fetch their pointer from zero page this way. The final access then follows
  the data-bank rules. Two boards need this: one sets the data bank to `0x84` and reads ROM
  through `(zp),Y` with a pointer held in zero-page RAM.
- PHA, PLA, PHP, PLP, JSR, RTS, BRK, RTI, CALLF and RETF always use `0x0100`–`0x01ff` on the low
  bus.
- JMP (ind) reads its pointer through the **data** path (data-bank rules), with the NMOS page-wrap
  bug.

### Interrupts in the CPU

- Reset, IRQ, NMI and BRK all take the same entry path.
- Entry order: push the code bank (to the hidden stack), PCH, PCL, then P (B clear for hardware
  interrupts); set I; **force the code bank to 0**.
  - Three boards need that forced bank 0: their handlers jump through ROM pointers that only work
    in bank 0.
  - MAME notes that some programs suggest BRK doesn't always push the bank **(uncertain)**.
- Vector fetch:
  - When the vector-enable register is nonzero, the NMI vector comes from `0x7ffa`/`0x7ffb` and
    the IRQ/BRK vector from `0x7ffe`/`0x7fff` (section 3). There are no bus reads for the vector
    then.
  - Otherwise the vector is read from bank 0 `0xfffa`/`0xfffe`, which is ROM offset
    `0x00fffa`/`0x00fffe`.
  - Reset always reads ROM `0x00fffc`/`0x00fffd`.
- RTI pulls P, PCL, PCH and then the code bank.
- Cycles in MAME's model: BRK and interrupt entry take 8 cycles with vectors from ROM (the stock
  7 plus the bank push), or 6 when the vector registers supply the vector. RTI takes 7.
- NMI is edge-triggered and IRQ is level-triggered, as on a stock 6502.

### XaviX 2000 / 2002 CPU differences (brief)

- They add many opcodes in the NMOS-illegal slots:
  - four extra 8-bit registers J, K, L and M, with ALU and load/store forms for each;
  - two 24-bit pointer registers PA and PB, with load, store, increment, decrement and
    ALU-through-pointer forms;
  - PHX, PHY, PLX, PLY and STZ;
  - accumulator CLR, NOT, NEG, INC, DEC and ASR;
  - BIT #imm, CMC, SEV, JMPF (ind) and the far JMP `5c`.
- The undocumented NMOS opcodes are gone in those slots.
- The bank byte goes on the normal stack.
- MAME clocks the 2002 at 2 × 21.477 MHz. Three original-chip boards in this driver are also run at
  2× because they misbehave at 1× **(uncertain)**; they may really be newer chips.

---

## 2. Memory map

### The low bus (`0x0000`–`0x7fff`, the same in every bank below `0x80`)

| Address | What |
| --- | --- |
| `0x0000`–`0x3fff` | Internal RAM, 16 KB. Zero page and the stack are the first two pages; `0x00fe`/`0x00ff` are the bank registers. |
| `0x4000`–`0x4fff` | "Memory emulator / text array": generated patterns for tile maps (section 4) |
| `0x5000`–`0x5fff` | Unmapped |
| `0x6000`–`0x67ff` | Sprite RAM (256 sprites, 8 tables) |
| `0x6800`–`0x68ff` | Palette, low byte of each entry (hue and saturation) |
| `0x6900`–`0x69ff` | Palette, high byte of each entry (lightness and extension bits) |
| `0x6a00`–`0x6a1f` | Segment registers: 16 tile-data base addresses, 2 bytes each |
| `0x6fc8`–`0x6fcf` | Tile layer 1 registers (8) |
| `0x6fd0`–`0x6fd7` | Tile layer 2 registers (8) |
| `0x6fd8` | Sprite addressing mode |
| `0x6fe0`–`0x6fe6` | Sprite DMA |
| `0x6fe8`–`0x6fea` | "Arena": horizontal clip window |
| `0x6ff0`–`0x6ff2` | Colour mixing / effect registers |
| `0x6ff8` | Display control and interrupt flags |
| `0x6ff9` | PAL/NTSC flag (read) |
| `0x6ffa`, `0x6ffb` | Raster interrupt X and Y |
| `0x6ffc`–`0x6fff` | Light gun / pen 1 position (read) |
| `0x7400`–`0x757f` | Sound RAM, plain RAM as far as anyone can tell. One board tests it; no program is seen using it. |
| `0x75f0`–`0x75ff` | Sound control |
| `0x7810` | Slot register, written at start-up, effect unknown |
| `0x7900`–`0x7902` | External bus interface control |
| `0x7980`–`0x7987` | General DMA |
| `0x7a00`–`0x7a03` | I/O ports 0 and 1: data and direction |
| `0x7a80`, `0x7a81` | I/O event interrupt enable and status/ack |
| `0x7b00`, `0x7b01`, `0x7b10`, `0x7b11` | Analog / mouse ports 0-3 |
| `0x7b18`–`0x7b1b` | Light gun / pen 2 position (read) |
| `0x7b80`, `0x7b81` | ADC result and control |
| `0x7b82`, `0x7b83` | Sleep control: named, not emulated |
| `0x7c00`–`0x7c03` | Timer |
| `0x7ff0`, `0x7ff1` | Barrel shifter |
| `0x7ff2`–`0x7ff6` | Multiplier |
| `0x7ff9` | Vector enable |
| `0x7ffa`, `0x7ffb` | NMI vector low/high |
| `0x7ffc` | IRQ source flags (read) |
| `0x7ffd` | Read by some programs, meaning unknown; a watchdog write on SuperXaviX |
| `0x7ffe`, `0x7fff` | IRQ vector low/high |

MAME leaves other addresses unmapped. Unmapped reads are open bus, and we don't know their real
value **(uncertain)**.

At power-on MAME fills RAM with `0xff`, except the battery-backed part. One program needs that: it
shows a pause menu over its start-up screen otherwise. MAME does it only at power-on, not on every
reset, because another program keeps a secret-mode toggle in RAM across resets.

### The external bus (24-bit, `0x000000`–`0x7fffff`)

The ROM is linear and starts at 0. Data addresses and opcode addresses are both masked with
`0x7fffff`, so bank `0x80 | n` is the same ROM bank as `n`. What MAME's board configs map:

| Board type | External bus |
| --- | --- |
| 1 MB ROM | ROM `0x000000`–`0x0fffff`, mirrored through `0x7fffff` |
| 2 MB ROM | ROM `0x000000`–`0x1fffff`, mirrored |
| 4 MB ROM | ROM `0x000000`–`0x3fffff`, mirrored (also at `0x400000`) |
| Plain config | The whole `0x000000`–`0x7fffff` window reads the ROM (8 MB maximum) |
| Cartridge consoles | `0x000000`–`0x5fffff` is the cartridge (or the internal ROM when no cartridge is in); `0x600000`–`0x7fffff` is the console's internal ROM, at the same offsets |
| Slot TV unit | The whole `0x000000`–`0x7fffff` is the cartridge |

- When video, sound or DMA reads the ROM, the address is masked to the ROM size. A plain
  power-of-two mirror covers every case MAME handles.
- Writes to ROM are ignored. Cartridges can take writes (bus control, peripherals).
- The maximum ROM is 8 MB.
- MAME doesn't know what the top address bit (bank `0x80`+) really means beyond "ROM only". Many
  DMA and tile-base values set it, and treating it as plain ROM works **(uncertain)**.

### How video, sound and DMA read memory

These units take a 24-bit address `b:aaaa` and read it the way CPU data reads would with data bank
`b`, minus the zero-page special case:

- `b` `0x80` or above: ROM.
- `b` below `0x80` and `aaaa` `0x8000` or above: ROM at `(b << 16) | aaaa`.
- `b` below `0x80` and `aaaa` below `0x8000`: the low bus, limited to RAM `0x0000`–`0x3fff`, the
  text array, sprite RAM, palette RAM and the segment registers. Anything else reads 0.

So tile maps, tile data and samples can sit in RAM if their address is in bank 0-`0x7f` below
`0x8000`.

### Battery-backed RAM

Boards with NV RAM keep the **top 4 KB of internal RAM** (`0x3000`–`0x3fff`). MAME's default for an
unsaved board is all `0xff`, or all `0x00` for one cartridge console. MAME doesn't know how much RAM
the real battery covers **(uncertain)**.

### SuperXaviX additions (brief)

- Bitmap-layer palette at `0x6c00`–`0x6dff`.
- Extended 32-bit segment registers at `0x6a40`–`0x6a7f`.
- Bitmap plotter at `0x6f60`–`0x6f67`.
- Hue/saturation/lightness palette access ports at `0x6f78`–`0x6f7f`.
- CRTC-like registers at `0x6f80`–`0x6fa7`.
- Bitmap parameters at `0x6fb0`–`0x6fc7`.
- Extended bus registers at `0x7909`, `0x790b` and `0x790d`.
- Three more I/O ports at `0x7a10`–`0x7a32`.
- An extra ROM region reached by an address bit above 24.

---

## 3. Interrupts and timers

### Lines

- **NMI = vertical blank.** It fires once per frame when display control `0x6ff8` bit 5 is set.
  MAME raises it at the start of vertical blank. It also sets `0x6ff8` bit 7. Writing `0x6ff8`
  with bit 7 set releases the line.
- **IRQ = the OR of the sources in `0x7ffc`.** It is level-triggered: it stays asserted while any
  source bit is set.

### IRQ source register `0x7ffc` (read; writes ignored)

| Bit | Source | Set when | Cleared by |
| --- | --- | --- | --- |
| 7 | Sound tempo timers | Any tempo timer pending and enabled (`0x75fe`) | Clearing the pending bits in `0x75fe` |
| 6 | Raster / "picture" | Raster position reached while `0x6ff8` bit 4 is set | Writing `0x6ff8` bit 6, or clearing `0x6ff8` bit 4 |
| 5 | General DMA done | A DMA started with bit 6 set finishes | Writing `0x7980` with bit 7 set |
| 4 | Timer | The timer underflows with its IRQ enable set | Writing `0x7c00` with bit 7 set |
| 3 | I/O event | Any enabled bit set in `0x7a81` | Acking every active bit in `0x7a81` |
| 2 | ADC conversion | Not generated in MAME **(uncertain)**. Programs ack it by reading and writing back `0x7b81`. | |
| 1-0 | Unused / unknown | | |

Programs read `0x7ffc` in the IRQ handler. Most check DMA (bit 5) first.

### Display control `0x6ff8`

| Bit | Read | Write |
| --- | --- | --- |
| 7 | Vertical-blank (NMI) flag | 1 = release NMI |
| 6 | Raster IRQ flag | 1 = ack raster IRQ (clears source bit 6) |
| 5 | Vertical-blank NMI enable | Same |
| 4 | Raster IRQ enable. Clearing it also drops a pending raster IRQ; one board stalls forever otherwise. | Same |
| 3-0 | Stored and read back, meaning unknown | Same |

A write stores only bits 0-5, so it also clears flags 6 and 7 in the readback. Programs always
read-modify-write this register.

### Raster interrupt

- `0x6ffa` holds X and `0x6ffb` holds Y. Writing Y arms the interrupt for that screen position.
- After each firing, MAME re-arms it for the same position in the next frame; one board needs
  that.
- When it fires with `0x6ff8` bit 4 set: set `0x6ff8` bit 6 and source bit 6, and render the
  picture up to this line so that mid-frame changes take effect.
- X counts pixels on MAME's 256-wide line. The real units and line length are unknown
  **(uncertain)**.

### Vector registers

- `0x7ff9`: vector enable. Any nonzero value makes NMI use `0x7ffa`/`0x7ffb` and IRQ/BRK use
  `0x7ffe`/`0x7fff`. 0 means the vectors come from ROM `0x00fffa`/`0x00fffe`.
- All four vector bytes are readable; two programs read them back.
- Everything is 0 after reset.

### Timer `0x7c00`–`0x7c03`

| Address | Read | Write |
| --- | --- | --- |
| `0x7c00` | Control as last written, with bit 7 set by an underflow | Bit 0: 1 = load the counter from the base value and start, 0 = stop. Bit 6: IRQ enable. Bit 7: 1 = ack the timer IRQ. Bit 1 is set by some programs; meaning unknown (reload?). |
| `0x7c01` | Base value | Base value |
| `0x7c02` | Prescaler | Low 4 bits *n*: count at CPU clock / 2^(n+1), so 10.74 MHz for 0 down to 327.7 Hz for `0xf` |
| `0x7c03` | Current count | — |

- The counter counts **down** from the base value.
- When it goes from `0x00` to `0xff`: if bit 6 is set, set source bit 4 and status bit 7. Either
  way MAME stops the counter there and doesn't reload it **(uncertain**: MAME isn't sure of the
  direction, the reload or whether counting goes on).
- One pair of boards reads `0x7c03` without interrupts to time the gap between two sensor pulses,
  so the current count has to tick in real time.
- The prescaler runs from the CPU clock, so it doubles on the boards clocked at 2×. MAME isn't
  sure that's right **(uncertain)**.

### I/O events `0x7a80`/`0x7a81`

- `0x7a80`: enable mask for four event inputs (bits 0-3).
- `0x7a81` read: the active events.
- `0x7a81` write: 1 bits ack those events. Source bit 3 clears when none are left.
- An event input that fires while its enable bit is set becomes active and raises source bit 3.

Known event inputs:

| Bit | Input |
| --- | --- |
| 0 | Motion-ball pulses on the football boards; a light gun on one board, fired once per frame |
| 3 | Steering-wheel pulses on the truck board |

Bits 1-2 are unused by known boards.

### Sound tempo timers

These are in section 7. They raise source bit 7.

---

## 4. Video

### Screen and timing

- MAME's model: 256 × 256 total, visible area 256 × 224 (lines 16-239), 60 Hz on NTSC boards and
  50 Hz on PAL boards. The CPU clock doesn't change for PAL; MAME notes that other clocks should
  **(uncertain)**.
- MAME's 256-line frame is a convenience; a real NTSC field is probably 262 lines and a PAL field
  312 **(uncertain)**.
- At 21.477 MHz and 60 Hz a frame is about 357,955 CPU cycles.
- Vertical blank (NMI) begins after line 239.
- MAME draws the whole frame at once, except that palette writes and raster IRQs first render the
  picture down to the current line. A per-line renderer is the better design for us.
- `0x6ff9` reads the region:
  - NTSC boards read `0x00`.
  - PAL boards read with bit 4 set, either `0x10` or `0xff`; programs only test bit 4.
  - Some programs choose their tile sets from it.

### Drawing order and priority

For each line:

1. Fill the line with **palette entry 0's colour** inside the arena window and black outside it.
   Reset the priority buffer to 0.
2. Draw tile layer 1, then tile layer 2, then sprites (index 255 down to 0).
3. Each pixel carries a 4-bit priority. A pixel is drawn if its priority is **at least** the value
   already in the priority buffer, and then it writes its own priority there.
   - With equal priorities, later wins: layer 2 over layer 1, sprites over both, lower sprite
     index over higher.
   - MAME notes that sprite-against-sprite priority looks wrong whichever list order it uses
     **(uncertain)**.

**Transparency comes from the palette, not the pixel value.** A pixel is transparent when the hue
field of its palette entry (`0x68xx` bits 0-4) is 24-31. Pixel value 0 is not inherently
transparent.

### Arena (horizontal clip window) `0x6fe8`–`0x6fea`

| Address | What |
| --- | --- |
| `0x6fe8` | Arena start. Read back as written. |
| `0x6fe9` | Arena end. Read back as written. |
| `0x6fea` | Control. Bit 0 enables the clip. |

- With the clip on and neither value `0x00` nor `0xff`:
  - visible pixels run from X = end − 2 to X = start − 3;
  - outside that the line is black and nothing is drawn.
  - MAME tuned the −2 and −3 against hardware footage; the register names look swapped, but this
    is the observed behaviour.
- Reading `0x6fea` toggles bit 6 on every read. That is a fake to pass a wait loop; the bit may
  mean interlace field or blanking **(uncertain)**.
- Writing bit 7 doesn't stick. One program waits on it in the IRQ, perhaps for horizontal blank
  **(uncertain)**.

### Colour mixing `0x6ff0`–`0x6ff2`

- `0x6ff0`/`0x6ff1`: a palette-format colour, perhaps an effect colour.
- `0x6ff2`: control. Programs set it to 7 after clearing the other two. Bits 5-7 seem to turn on a
  TV-static effect, which one board uses.
- MAME stores these registers and does nothing else **(uncertain)**.

### Palette

- 256 entries.
- Entry *n* is the 16-bit word `(0x69nn << 8) | 0x68nn`.

| Bits | Field |
| --- | --- |
| 0-4 | Hue, 0-23 around the colour wheel. 24-31 means transparent. |
| 5-7 | Saturation, 0-7 |
| 8-12 | Lightness, 0-31 |
| 13 | Extra low bit of hue, ignored |
| 14 | Extra low bit of saturation, ignored |
| 15 | Extra low bit of lightness, ignored |

The extension bits make 6-bit hue, 4-bit saturation and 6-bit lightness. The SuperXaviX palette
ports read and write in that wider form; MAME ignores the extra bits when showing colours.

MAME's colour conversion is its own approximation **(uncertain**: it says "the palette conversion
needs work"):

- The 24 hues step in quarters around the wheel: red, orange, yellow, ..., green, ..., cyan, ...,
  blue, ..., magenta, ... back towards red. Each is a fully saturated RGB colour with channels in
  steps of 0.25.
- Luma Y = lightness / 20. Chroma C = saturation / 5.
- Take Z, the NTSC luma of the hue colour (0.299 R + 0.587 G + 0.114 B). Scale C down so the result
  stays in range: by Y / Z when Y < Z, or by (1 − Y) / (1 − Z) otherwise.
- Each channel = (hue channel − Z) × C + Y. Multiply by 0.92 (MAME dims it slightly), clamp to
  0..1 and scale to 8 bits.

### Segment registers `0x6a00`–`0x6a1f`

- Sixteen 24-bit bases with 256-byte granularity.
- Segment *s* = `(byte[2s+1] << 16) | (byte[2s] << 8)`.
- Tile and sprite addressing modes add a tile offset to segment 0 or to a segment picked by the
  tile number's top bits.

### Pixel data format (layers and sprites)

- A tile is a **bitstream, LSB first**: pixel bits are taken from bit 0 of a byte upwards, then the
  next byte.
- Each pixel is *bpp* bits, low bit first.
- Rows are packed back to back with no padding: a row is width × bpp bits. Row *r* starts
  r × width × bpp bits into the tile.
- A tile's size in bytes is width × height × bpp / 8.
- Colour index = (pixel + 16 × palette) & `0xff`. Above 4 bpp, the low (bpp − 4) bits of the
  palette number are cleared first; one board sets an odd palette number with 5 bpp data and
  expects the even one.
- Flip X reverses pixel order within the tile row. Flip Y reads row (height − 1 − r).

### Tile layers

There are two layers with eight registers each: layer 1 at `0x6fc8`–`0x6fcf` and layer 2 at
`0x6fd0`–`0x6fd7`. All registers read back.

| Reg | Bits | Meaning |
| --- | --- | --- |
| 0 | | Page of the tile-number low bytes |
| 1 | | Page of the tile-number middle bytes (16- and 24-bit modes) |
| 2 | | Page of the tile-number high bytes (24-bit mode), or of the per-tile attribute bytes |
| 3 | 7 | Flip Y for every tile |
| 3 | 6 | Flip X for every tile |
| 3 | 5-4 | Tile and map size (table below) |
| 3 | 3-1 | bpp − 1 (1 to 8 bpp) |
| 3 | 0 | Unused |
| 4 | | Scroll X |
| 5 | | Scroll Y |
| 6 | 7-4 | Palette (16-colour bank) |
| 6 | 3-0 | Priority |
| 7 | 7 | Layer enable |
| 7 | 6-0 | Mode (table below) |

Size field (reg 3 bits 5-4). The map is always 256 × 256 pixels:

| Value | Tile size (w × h) | Map size (columns × rows) |
| --- | --- | --- |
| 0 | 8 × 8 | 32 × 32 |
| 1 | 16 × 8 | 16 × 32 |
| 2 | 8 × 16 | 32 × 16 (MAME's guess, **uncertain**) |
| 3 | 16 × 16 | 16 × 16 |

**Fetching the tile number:**

- For the tile at map column *c*, row *r*, the index is k = r × columns + c.
- Low byte = memory at `(reg0 << 8) + k`. Middle byte, in every mode except `0x00` and `0x08`, =
  memory at `(reg1 << 8) + k`. High byte, in mode `0x04` only, = memory at `(reg2 << 8) + k`.
- These are 16-bit addresses read through the video read rules (section 2), so the map is in RAM
  (or the text array) for pages below `0x80` and in ROM bank 0 for `0x80`–`0xff`.
- A map can run past 256 entries; a 32 × 32 map takes 4 pages of low bytes.
- If reg 0 is 0, MAME takes the low byte as 0 without reading. MAME says that's probably not the
  real rule **(uncertain)**.
- **Tile number 0 is never drawn**, in any mode.

**Scrolling:**

- Line Y of the screen shows map line (Y + scroll Y) & 255.
- Tile column *c* is drawn at X = c × tile width + scroll X, and again 256 pixels to the left, so
  the layer wraps horizontally.
- MAME has no per-line scroll table; per-line effects come from programs rewriting the registers
  in raster IRQs.

**Modes (reg 7 bits 6-0).** "Tile-based" means address = segment 0 + tile × (w × h / 8) × bpp.

| Mode | Tile number | Address of the tile data |
| --- | --- | --- |
| `0x00` | 8-bit | Tile-based |
| `0x01` | 16-bit | Tile-based |
| `0x02` | 16-bit | **8-byte steps**: segment = bits 15-13, address = segment + (bits 12-0) × 8 |
| `0x03` | 16-bit | **Byte offset**: segment = bits 15-12, address = segment + bits 11-0. One program uses it, in one dialog box. |
| `0x04` | 24-bit (reg 2 = high byte) | The tile number **is** the 24-bit address |
| `0x07` | 24-bit (reg 2 = high byte) | Tile number × 8, as for the sprites. The drawing board's map steps by 20 for each 16×16 tile of 5 bits. |
| `0x08` | 8-bit, plus an attribute byte | Tile-based |
| `0x09` | 16-bit, plus an attribute byte | Tile-based |
| `0x0a` | 16-bit, plus an attribute byte | 8-byte steps, as `0x02` |
| `0x0b` | 16-bit, plus an attribute byte | Byte offset, as `0x03` |
| `0x13` | 16-bit, **inline header** | Header address = segment (bits 15-12) + bits 11-0 |
| `0x14` | 24-bit, **inline header** | Header address = low and middle bytes, plus the byte from reg 2's page as bits 23-16 |

How the mode bits work out:

- Bit 1 selects segment addressing; bit 0 then picks byte offsets over 8-byte steps.
- Bit 3 adds an attribute byte from reg 2's page at the same index *k*. Its high nibble replaces
  the layer palette and its low nibble replaces the layer priority. It applies in every mode
  except 24-bit and inline-header.
- Bit 4 selects the inline header.
- MAME tests for mode `0x04` with an exact compare, so other values with bits 2 and 4 set aren't
  handled **(uncertain)**.
- Mode `0x0d` is SuperXaviX only: tile-based from a 32-bit extended segment.

**Inline header (modes `0x13`, `0x14`):**

- The tile data starts with header bytes; the pixels follow the last header byte.
- In the first header byte, the high nibble is the palette, overriding reg 6. The low nibble is a
  command:
  - Odd value: set the flips from it. Bit 2 is flip X and bit 3 is flip Y; bit 1 has no known
    meaning. These flips **replace** reg 3's flips.
  - Even value: no flip, so reg 3's flips are cleared too. Even values other than 6 haven't been
    seen.
  - 6: end of header.
- Further header bytes are skipped until one has low nibble 6. Pixel data starts on the next
  byte.
- MAME doesn't decode the later header bytes **(uncertain)**.

### Text array / "memory emulator" `0x4000`–`0x4fff`

A fixed data source that tile-map pages can point at:

| Offset | Read | Write |
| --- | --- | --- |
| `0x000`–`0x0ff` | The offset's low byte with its nibbles swapped | Ignored |
| `0x100`–`0x1ff` | Low nibble = the offset's high nibble; high nibble = the inverted low nibble | Ignored |
| `0x200`–`0x2ff` | Low nibble = the inverted high nibble; high nibble = the low nibble | Ignored |
| `0x300`–`0x3ff` | Both nibbles inverted and swapped | Ignored |
| `0x400`–`0x7ff` | Latch 0, whatever the offset | Sets latch 0 |
| `0x800`–`0xbff` | Latch 1 | Sets latch 1 |
| `0xc00`–`0xfff` | Latch 2 | Sets latch 2 |

- "Inverted" means the nibble XOR `0xf`.
- The latches are 0 after reset.
- The patterns make tile-number ramps without a map in RAM. MAME's patterns are its reading of
  what programs expect **(uncertain)**.

### Sprites

There are 256 sprites. Sprite RAM `0x6000`–`0x67ff` holds eight 256-byte tables, indexed by
sprite number *i*:

| Table | Contents |
| --- | --- |
| `0x6000 + i` | Attribute 0: bits 7-4 palette; bits 3-1 bpp − 1; bit 0 mirrors the X high bit |
| `0x6100 + i` | Attribute 1: bits 7-4 priority; bit 3 height (0 = 8, 1 = 16); bit 2 width (0 = 8, 1 = 16); bit 1 flip Y; bit 0 flip X |
| `0x6200 + i` | Y |
| `0x6300 + i` | X |
| `0x6400 + i` | X high bit (only bit 0 is kept) |
| `0x6500 + i` | Address / tile number, low byte |
| `0x6600 + i` | Address / tile number, middle byte |
| `0x6700 + i` | Address / tile number, high byte |

- Bit 0 of attribute 0 and the `0x64xx` byte are the same bit: a write to either updates the
  other. This is MAME's mirroring, chosen because programs write the bit in both places
  **(uncertain)**.
- MAME clears sprite RAM at reset; one program never initialises `0x6400`–`0x64ff`.

**Position:** the X and Y values give the sprite's centre, relative to the centre of the screen.

- Y: flip all 8 bits, read the result as a signed byte *s*. The top line = s + 129 − height / 2.
- X: read X as a signed byte *s*. The left column = s + 128 − width / 2.
- If the left column comes out below −128, add 384, so the sprite wraps.

**The X high bit (uncertain, a MAME hack):**

- Some programs need a ninth X bit: negative X with the high bit 0 moves the sprite another 128
  left, and positive X with the high bit 1 moves it 128 right.
- Others never set `0x64xx` and break if it is used.
- MAME ignores the bit until a program first writes anything to `0x6400`–`0x64ff`, then uses it
  from then on. It notes that some register must really switch it.

**Sprite addressing mode `0x6fd8`** (read/write; bit 7 ignored; one program needs readback):

| Value | Tile number | Address of the sprite data |
| --- | --- | --- |
| `0x00` | Low byte | Tile-based from segment 0: tile × w × h × bpp / 8 |
| `0x01` | Low + middle | Tile-based, as `0x00` |
| `0x02` | Low + middle | Segment = tile bits 15-13, address = segment + (tile bits 12-0) × 8 |
| `0x04` | Low + middle + high | The 24-bit value is the address |
| `0x05` | Low + middle | As `0x01` (SuperXaviX use) |
| `0x07` | Low + middle + high | Address = value × 8 (SuperXaviX only) |
| others | | Unknown. MAME shows a warning. `0x03`, `0x13` and `0x14` appear in MAME's notes but aren't handled. |

Sprites have no inline header in MAME.

**Counts and limits:**

- MAME checks all 256 sprites on every line, with no per-line limit and no enable bit.
- Programs hide sprites by moving them off screen. Y values `0x80`, `0x81` and `0x00` are common
  for unused sprites.
- Real per-line limits are unknown **(uncertain)**.

### Raster effects

There is no line-scroll RAM. Programs make effects with the raster IRQ (`0x6ffa`/`0x6ffb`) and
mid-frame writes:

- layer registers, such as scroll changes partway down;
- palette changes;
- the raster Y register itself, which one program changes every frame for a ground effect.

Draw each line with the registers as they stand when that line is drawn.

### SuperXaviX video differences (brief)

- Double horizontal resolution: X positions are scaled by 2.
- A bitmap layer with its own 256-entry palette, drawn under the tile layers. Its base,
  window and bpp come from `0x6fb0`–`0x6fc7`.
- Extended segment registers and tile mode `0x0d`.
- A bitmap plotter.
- CRTC registers.
- Palette ports that read and write hue, saturation and lightness separately.
- MAME has to turn sprite and tile flips off for several SuperXaviX programs, so flips may work
  differently there **(uncertain)**.

---

## 5. DMA

### General DMA `0x7980`–`0x7987`

| Address | What |
| --- | --- |
| `0x7980` | Write: trigger and control. Read: status, always `0x00` (done) in MAME. |
| `0x7981`–`0x7983` | Source, 24-bit: low, middle, high. Readable; one program reads it back to modify it. |
| `0x7984`, `0x7985` | Destination, 16-bit: low, high. Readable. |
| `0x7986`, `0x7987` | Length in bytes, 16-bit: low, high. Readable. |

Trigger bits:

| Bit | Meaning |
| --- | --- |
| 0 | Start a transfer |
| 6 | Raise IRQ source bit 5 when done (two programs need it) |
| 7 | Ack the DMA IRQ (clears source bit 5); handlers write `0x80` |

The transfer:

- Copies length bytes. Each byte is read from source + *i* by the video read rules: ROM, or the
  low-bus RAM / sprite / palette / segment areas.
- Each byte is written to destination + *i* as a CPU data write with data bank 0, so it reaches
  the whole low bus, registers included, with their side effects (palette and sprite-RAM writes).
  Destinations at `0x8000` and above go to the external bus and are lost.
- MAME does the whole transfer the moment the trigger is written. Real duration and CPU stalls are
  unknown **(uncertain)**.
- The length registers read 0 afterwards; one cartridge console needs this. Source and destination
  aren't advanced.

### Sprite DMA `0x6fe0`–`0x6fe6`

| Address | What |
| --- | --- |
| `0x6fe0` | Write: trigger. Read: status, always `0x00` in MAME; programs wait for bit 6 to clear. |
| `0x6fe1`, `0x6fe2` | Source low, high (16-bit) |
| `0x6fe5` | Destination page within sprite RAM (offset = value × 256) |
| `0x6fe6` | Source block size: bytes copied into each 256-byte destination block. 0 means 256. |

Trigger bits:

| Bits | Meaning |
| --- | --- |
| 2-0 | Length in 256-byte destination blocks; 0 means 8 (all 2 KB) |
| 6 | Go |
| 7, 5-3 | Programs write fixed values such as `0x43`/`0x44`. Meaning unknown. |

The transfer:

- For each destination byte *j* from 0 to (blocks × 256) − 1: if (j & 255) is below the block
  size, write the next source byte to sprite RAM offset (destination + j) & `0x7ff`. Otherwise skip
  that destination byte.
- The source is read contiguously by the video read rules, treated as bank 0 plus the offset (it
  can run into bank 1).
- Writes follow the sprite-RAM rules, so the X high bit is mirrored.
- The trigger with bit 6 clear does nothing.
- MAME's notes call the block-size register's meaning a deduction from two programs
  **(uncertain)**.

---

## 6. Math unit

There is no divider in MAME's model: nothing in the map or in programs seen so far points to one.
There are two units.

### Multiplier `0x7ff2`–`0x7ff6`

| Address | Read | Write |
| --- | --- | --- |
| `0x7ff2` | Bit 7 accumulate; bit 1 multiplicand signed; bit 0 multiplier signed | Control: same bits. Bit 6 is sometimes set with bit 7; meaning unknown. |
| `0x7ff3` | Multiplicand | Multiplicand |
| `0x7ff4` | Multiplier | Multiplier. **Writing it starts the multiply.** |
| `0x7ff5`, `0x7ff6` | Result low, high | Set the result. One program loads a base value here to accumulate onto. |

- Result = multiplicand × multiplier as a 16-bit two's-complement product. Each operand is treated
  as signed or unsigned according to its control bit.
- With accumulate set, the product is added to the current 16-bit result, wrapping.
- MAME gives the result straight away. Programs put NOPs after the trigger, so the real unit takes
  a few cycles **(uncertain)**.

### Barrel shifter `0x7ff0`/`0x7ff1`

**Write `0x7ff1`** first: the value to shift.

**Write `0x7ff0`**: control, which also **starts the shift**.

| Bit | Meaning |
| --- | --- |
| 7 | Value is signed |
| 6 | Readback selects result low XOR result high |
| 3 | Readback selects result high (when bit 6 is clear) |
| 2-0 | Shift count *n* |

- Result = value × 2^n, a signed or unsigned 16-bit product, in the multiplier's result registers.
  It clears the accumulate mode and the multiplier-signed flag.

**Read `0x7ff0`**: bit 7 = signed flag, bit 6 and bits 2-0 as written. Bit 3 isn't returned.

**Read `0x7ff1`**:

- With bit 6 set: result low XOR result high.
- With bit 3 set: result high.
- Otherwise: result low.

One program uses the shifter heavily for 3D ground movement.

---

## 7. Sound

### Overview

- 16 voices of 8-bit samples, each with a wave mode, pitch, 4-bit gain and a stereo envelope.
- Mixed to stereo.
- Each voice's registers live in **main RAM**, in a page picked by `0x75f7`. The CPU writes them
  there, then starts the voice.
- The mixer runs at **21.477272 MHz / 128 = 167,791 Hz**: one sample per voice per tick. It stays
  at 21.477 MHz on the 2× boards.
- MAME's sound model is new and partly fitted to recordings. Treat its envelope timing, the pitch
  slide and the mixer gains as **uncertain**.

### Control registers

| Address | Read | Write |
| --- | --- | --- |
| `0x75f0`, `0x75f1` | Last value written | Voice run bits (voices 0-7, then 8-15). A 0→1 change **starts** that voice from its registers; a 1→0 change stops it. |
| `0x75f2`, `0x75f3` | 0 | 1 bits make those voices reload their live parameters (rate, mode, gain, envelope mode and addresses) without restarting |
| `0x75f4`, `0x75f5` | Voices still playing (1 = playing) | — |
| `0x75f6` | Master volume | Master volume, 0-255 (reset 255) |
| `0x75f7` | Register page (bits 5-0) | Voice registers sit at RAM page × 256, 16 bytes per voice. Pages 0 and 1 (zero page, stack) are invalid. MAME resets it to 2 because one program never sets it **(uncertain)**. |
| `0x75f8` | Cycle rate | Cycle rate (reset `0x0f`). Scales the tempo periods. No program changes it. |
| `0x75f9` | As written | Mixer: bit 7 mono (average L and R); bits 5-4 voice capacity (00 = 16 voices, 01 = 8, 1x = 4; voices beyond it in scan order are dropped); bits 2-0 amp code |
| `0x75fa`–`0x75fd` | Tempo 0-3 | Tempo for voice groups 0-3 (group = voice & 3). 0 pauses the group. |
| `0x75fe` | Bits 7-4 pending, bits 3-0 enable | Bits 3-0: tempo-timer IRQ enables. 1 bits in 7-4 clear those pending flags. |
| `0x75ff` | As written | DAC control: bit 7 scan mode; bits 6-5 gap; bits 4-2 lead; bits 1-0 lag (strobe timing, never changed by programs) |

### Voice registers

Each voice has 16 bytes in RAM at page × 256 + voice × 16:

| Offset | Meaning |
| --- | --- |
| `+0`, `+1` | Wave control, 16-bit little-endian: bits 1-0 wave mode, bits 15-2 rate |
| `+2`, `+3` | Start address, bits 15-0 |
| `+4`, `+5` | Loop address, bits 15-0 |
| `+6` | Wave bank, bits 23-16 of the sample address |
| `+7` | Unused / unknown |
| `+8` | Envelope config: bits 3-0 voice gain, bits 5-4 envelope mode |
| `+9` | Unused / unknown |
| `+a`, `+b` | Left envelope address, 16-bit. In envelope modes 0 and 3 the low byte is the left level. |
| `+c`, `+d` | Right envelope address / right level, likewise |
| `+e` | Envelope bank, bits 23-16 of the envelope addresses |
| `+f` | Unknown (envelope volume?) |

### Wave modes

| Mode | Source | End marker (`0x80`) |
| --- | --- | --- |
| 0 | RAM wavetable the CPU can edit live. MAME outputs silence for it and doesn't know where it reads from, perhaps sound RAM at `0x7400` **(uncertain)**. | — |
| 1 | Noise: a 16-bit LFSR (taps 0, 2, 3 and 5, shifting right). Seeded from the start address, or a fixed nonzero value if that is 0. Output is the LFSR's high byte as a signed value. The real seed and taps are unknown **(uncertain)**. | — |
| 2 | ROM samples, looping | Jump to the loop address |
| 3 | ROM samples, one-shot | Stop the voice |

**Sample format:**

- One byte per sample. The byte `0x80` is the end marker and plays as silence.
- Every other byte is an ordinary signed 8-bit sample, two's complement. MAME's code calls it
  "inverted sign-magnitude", but its conversion comes out as plain signed bytes.
- Samples are read at `(bank << 16) | position` by the video read rules, so a bank below `0x80`
  with an address below `0x8000` reads RAM.

**Pitch:**

- The position is fixed point with 14 fraction bits. It starts at the start address × 2^14.
- Each mixer tick it advances by the rate. Bytes per second = rate × 167,791 / 16,384 ≈ rate ×
  10.24.
- In MAME the running rate moves toward the register value by 1 per tick instead of jumping, which
  gives smooth pitch bends. That is a model choice **(uncertain)**.

**Looping:**

- In mode 2, reading `0x80` sets the position to the loop address.
- MAME uses loop address − 1 because loops sound out of tune otherwise; it doesn't know why
  **(uncertain)**.

### Envelopes

Each voice belongs to tempo group voice & 3.

**Tempo period**, in mixer ticks = round((cycle rate + 1) × 1024 / tempo). With the reset cycle rate
of `0x0f` that is 16384 / tempo ticks, so the tempo timer runs at about 10.24 × tempo Hz.

**Envelope step** = 16 tempo periods.

**Tempo 0 pauses** that group's envelopes and its timer.

- Real hardware resets the tempo registers to 0. Several programs never write them, so their voices
  never decay.
- MAME starts every group at tempo `0x80`, or `0x40` on the karaoke and music consoles. That is a
  hack to sound like recordings **(uncertain)**.

On each envelope step, per side (left and right):

| Mode | Behaviour |
| --- | --- |
| 0 | Direct: the level is the low byte of `+a` / `+c`, re-read each step, so the CPU can change it live |
| 1 | Nibble table: read the level byte at envelope bank : pointer, then add 1 to the pointer's **low 4 bits only** (wrapping within 16 entries). The pointer's low byte is written back to `+a` / `+c`. |
| 2 | Byte stream: read the level byte at envelope bank : pointer, write the pointer's low byte back to `+a` / `+c`, then add 1 to the pointer (16-bit) |
| 3 | Decay: level −= (level >> 4) + (1 if the low nibble is nonzero), stopping at 0. It starts from the `+a` / `+c` levels. |

- On start, modes 1 and 2 load their first level from the table at once.
- A voice stops when both levels reach 0.
- The write-back of the pointer into the register bytes is what MAME believes hardware does
  **(uncertain)**.

### Mixing

For each tick, voices are visited in a fixed scan order, and voices past the capacity limit in that
order are dropped:

- Scan mode 0 visits 0, a, 7, d, c, 6, b, 1, 4, e, 3, 9, 8, 2, f, 5.
- Scan mode 1 visits in bit-reversed order: 0, 8, 4, c, 2, a, 6, e, 1, 9, 5, d, 3, b, 7, f.

For each voice still in:

- Left contribution = sample × gain × (master / 255) × (left level / 255). The right side is the
  same with the right level.

The sums are scaled by amp × voices allowed × 3 / 128 and clamped to 16 bits. The amp table is
2, 4, 8, 12, 16, 20, 20, 20 for codes 0-7. With mono set, L and R are averaged.

These gain constants are MAME's fit to hardware recordings **(uncertain)**.

### Tempo-timer interrupts

- For each group *t* with its enable bit (`0x75fe` bit *t*) set and a nonzero tempo, a timer fires
  every tempo period (above).
- Each firing sets pending bit 4 + *t*. IRQ source bit 7 is set while any enabled group is pending.
- Writing `0x75fe` with bit 4 + *t* set clears that pending flag. Changing an enable bit restarts
  that timer.
- Several boards rely on these, including the UK karaoke cartridges.

---

## 8. Inputs

### I/O ports `0x7a00`–`0x7a03`

| Address | What |
| --- | --- |
| `0x7a00` | Port 0 data |
| `0x7a01` | Port 1 data |
| `0x7a02` | Port 0 direction (1 = output) |
| `0x7a03` | Port 1 direction (1 = output) |

- Reading a data register gives the external pins for input bits and the output latch for output
  bits.
- Writing data sets the latch. The pins show latch bits where the direction is output; other pins
  are left as the outside drives them.
- Writing a direction register re-drives the pins from the latch. The EEPROM wiring needs this.
- All four registers are 0 after reset.
- Buttons read **active high** on almost every board.
- On many boards port 1 bit 6 is the power switch: pressing it makes the program shut down.

### I2C EEPROM wiring

- Bit-banged on port 1. Output pins drive the line; input pins let SDA float high and, in MAME's
  model, let SCL fall low.
- SDA is read back on the same port-1 bit.

| Board | SDA | SCL | Notes |
| --- | --- | --- | --- |
| Standard (all I2C boards unless listed) | bit 3 | bit 4 | |
| Four-axis analog board | bit 3 | bit 2 | |
| Mahjong dial board | bit 1 | bit 0 | Open-drain: a pin is high unless it is an output driving 0. SDA reads back on bit 1. |
| One cartridge console (EEPROM in the cartridge) | bit 4 | bit 5 | SDA reads back on bit 4 |
| Second-generation dance-mat cartridge console (EEPROM in the cartridge) | bit 3 | bit 4 | |

EEPROM parts in MAME's configs: 24C02, 24C04 (24LC04 on some), 24C08 and 24C16. All are standard
I2C devices.

### ADC `0x7b80`/`0x7b81`

| Address | Read | Write |
| --- | --- | --- |
| `0x7b80` | The last conversion, 8-bit (`0xff` at reset) | Ignored |
| `0x7b81` | Random in MAME: a stand-in for a busy/done flag that one program polls **(uncertain)** | Control: the channel is bits 1-0 plus bit 4 (bit 4 selects channels 4-7) |

- In MAME a write to `0x7b81` converts the selected channel at once. A real conversion takes time
  and should raise IRQ source bit 2 **(uncertain)**.
- Bits 7 (an ack or done flag?), 6 (run or IRQ enable?) and 3-2 have unknown meanings.
- Unconnected channels read `0xff`.
- Uses on known boards:
  - battery level on channel 7;
  - analog buttons read as threshold levels on one quiz board;
  - drum pads on the second-generation dance-mat console, whose cartridges give 4 levels per pad:
    `0xa0`, `0x60`, `0x10` and `0x00`.

### Analog / mouse ports `0x7b00`, `0x7b01`, `0x7b10`, `0x7b11`

- Four 8-bit read ports. They read `0xff` when unconnected, and writes are ignored.
- MAME doesn't know whether they belong to the ADC **(uncertain)**.
- Boards wire them to:
  - trackball/stick axes, read as value XOR `0x7f`, plus 1 on one board;
  - a dial, read as value XOR `0x7f`;
  - a mouse X axis minus `0x10`.

### Other input devices

- **Light gun / pen** (`0x6ffc`–`0x6fff`):
  - Two guns, each a little-endian X and line of two bytes. The first raises I/O event bit 0 as the beam passes it, the
    second bit 1. On the two-gun boards the triggers are port 0 bits 0 and 1.
  - Both programs add up every line's reading and take the middle, and drop a line count of `0xef` or `0xf0` and up.
  - One board adds `0x20` to the first byte and fires I/O event bit 0 every frame.
  - Unconnected reads give `0xff`.
- **Steering wheel** (truck board):
  - The wheel's direction is on port 0 bit 7 (1 = right).
  - While the wheel is off centre, I/O event bit 3 fires at a rate that should follow the angle.
    MAME uses a fixed 20 Hz **(uncertain)**.
- **Motion football** (two boards):
  - The ball fires I/O event bit 0 when it starts moving and again when it stops.
  - The program times the gap with the timer's current count (`0x7c03`) to judge throw strength.
  - MAME fires at 800 Hz while the input is held **(uncertain)**.
  - In arqPLUG X is the ball. It pulses every 46 lines while held: the program takes gaps of 23 to 40 steps
    of 2048 cycles as the ball moving, and closer pulses as nothing.
  - The timer runs with its interrupt off here and has to start over from its reload value at 0.
- **Rackets and swords** (the console's tennis, a table tennis unit, a sword unit), by radio to port 1 bit 0:
  - A code is a low start bit, six bits highest first and a high stop bit; its fall raises I/O event bit 0. A bit is
    about 7434 cycles on the console and the sword unit and about 4600 on the table tennis unit.
  - Each program looks the code up in the same table. A result's bit 0 is the player, bit 7 the family (a racket's other
    side, a sword's trigger), and bits 1 and 2 how hard: `0x10`, `0x12`, `0x14`, `0x16` and `0xe0`, `0xe2`, `0xe4`,
    `0xe6`, plus the player. The sword unit has a second table, used with port 1 bit 5 low.
  - The sword unit's `0x18` and `0x19`, both within a second of power-on, open a test.
  - `0xe0` tosses the ball and a swing about half a second later serves it.
- **Fishing rod** (one console cartridge), read from the programs of the two radio chips, which are dumped with it:
  - The rod's radio chip talks to one in the cartridge, and that one talks to the program over two lines: data on
    port 0 bit 7 both ways, and a clock each, the program's on port 0 bit 5 and the chip's on port 1 bit 2. All rest
    high.
  - Whoever wants to speak pulls its clock low. The other pulls both of its lines low, and both let go. The chip's
    turn also raises I/O event bit 2.
  - Each change of the speaker's clock is a bit, highest first, and the listener's clock follows it. Two more
    changes end the message.
  - The program sends `81 01` and a byte that shakes the rod. The answer is `81 02`, a byte of buttons, and a byte
    with the rod's tilt in the high half (8 is level) and the reel in the low half (bit 3 the sign, then the speed;
    negative winds the line in).
  - The buttons are bits 2 to 7: A, B, up, left, right, down.
  - This console's own buttons are on the extra port. The rod's do the same things, so only the rod's are pressed:
    both together count each press twice.
  - In arqPLUG X and Y tilt the rod, R winds in and L lets out. How fast a real rod moves and its reel spins up are
    guesses.
- **Cartridge karaoke / dance consoles**:
  - Port 0 output bits pick one of seven rows of buttons (one-hot, bits 0-6).
  - Port 1 bits 0 and 1 read two buttons from the selected row.
  - The music console with 2× clock instead reads four lines on port 0 bits 0-3, each the AND of
    the select bits with a group's buttons (bits 1-3).
  - The cartridge bus control at `0x7900`–`0x7902` is passed to the cartridge, which uses it to
    switch between ROM and its own peripherals.

---

## 9. Board variants (MAME 0.289, 104 original-XaviX sets in the main driver)

All boards share the chip; they differ by ROM size, saving, video standard, clock and extra
devices. Counts are sets using each config.

| Config | ROM / map | Save | Video | Extra | Sets |
| --- | --- | --- | --- | --- | --- |
| Plain | full 8 MB window | — | NTSC | — | 7 |
| 1 MB | 1 MB mirrored | — | NTSC | — | 7 |
| 2 MB | 2 MB mirrored | — | NTSC | — | 14 |
| 4 MB | 4 MB mirrored | — | NTSC | — | 7 |
| Plain, PAL | 8 MB | — | PAL 50 Hz | — | 1 |
| 1 MB, PAL | 1 MB | — | PAL | — | 3 |
| 2 MB, PAL | 2 MB | — | PAL | — | 1 |
| 4 MB, PAL | 4 MB | — | PAL | — | 1 |
| 1 MB + NV RAM | 1 MB | 4 KB NV RAM | NTSC | — | 3 |
| 2 MB + NV RAM | 2 MB | NV RAM | NTSC | — | 5 |
| 4 MB + NV RAM | 4 MB | NV RAM | NTSC | — | 3 |
| 1 MB + NV RAM, PAL | 1 MB | NV RAM | PAL | — | 3 |
| 4 MB + NV RAM + mouse axis | 4 MB | NV RAM | NTSC | Analog port 2 from a mouse axis | 1 |
| 24C02, 4 MB | 4 MB | 24C02 | NTSC | — | 5 |
| 24C02, 2 MB | 2 MB | 24C02 | NTSC | Light gun, per-frame I/O event | 1 |
| 24C02, 4 MB, 2× clock | 4 MB | 24C02 | NTSC | CPU at 42.95 MHz | 1 |
| 24C02, 2 MB, mahjong | 2 MB | 24C02 (bits 1/0) | NTSC | Dial on analog port 0 | 1 |
| 24C04, 1 MB | 1 MB | 24C04 | NTSC | — | 2 |
| 24C04, 2 MB | 2 MB | 24C04 | NTSC | — | 2 |
| 24C04, 4 MB | 4 MB | 24C04 | NTSC | — | 2 |
| 24C04, 4 MB, four axes | 4 MB | 24C04 (SCL on bit 2) | NTSC | Two 2-axis analog inputs on the analog ports | 1 |
| 24C08, 4 MB | 4 MB | 24C08 | NTSC | — | 3 |
| 24C16, 4 MB | 4 MB | 24C16 | NTSC | — | 5 |
| 4 MB, 2× clock | 4 MB | — | NTSC | CPU at 42.95 MHz | 1 |
| Truck wheel | 4 MB | — | NTSC / PAL | Wheel (port 0 bit 7 + I/O event bit 3) | 1 + 1 |
| Motion football | 4 MB | — | NTSC | Ball (I/O event bit 0) | 2 |
| Two-axis TV toy | 2 MB | — | NTSC | Four analog ports from two sticks | 1 |
| Karaoke cartridge console | cartridge + internal ROM at 6 MB | — | NTSC | Button multiplexer; default tempo `0x40` | 8 |
| Karaoke cartridge console, variant | same | — | NTSC | Same; default tempo `0x40` | 1 |
| Music cartridge console | same | — | NTSC | CPU 2×, 4-line multiplexer; default tempo `0x40` | 1 |
| Dance-mat cartridge console | same | — | NTSC | — | 1 |
| Rhythm cartridge console | same | NV RAM | NTSC | — | 1 |
| Rhythm cartridge console, Korean | same | NV RAM | NTSC | — | 1 |
| Rhythm cartridge console 2 | same | NV RAM + cartridge EEPROM (bits 3/4) | NTSC | Drum pads on ADC 0/1 | 1 |
| Drum cartridge console | same | 24C02 | NTSC | — | 1 |
| Rhythm cartridge console, Japan | same | 24C02 + NV RAM (default `0x00`) | NTSC | — | 1 |
| Cartridge console with EEPROM in the cartridge | same | NV RAM + cartridge EEPROM (bits 4/5) | NTSC | — | 1 |
| Robot-toy cartridge console | same | NV RAM | NTSC | — | 1 |
| Slot TV unit | whole 8 MB is the cartridge | NV RAM | NTSC | — | 1 |

Totals:

| Group | Sets |
| --- | --- |
| ROM-only (any size, NTSC or PAL) | 41 |
| NV RAM (including the mouse-axis board) | 15 |
| I2C EEPROM | 23 |
| 2× clock without EEPROM | 1 |
| Wheel / ball / analog toys | 5 |
| Cartridge consoles | 19 |
| **All** | **104** |

Notes for the board table:

- **PAL** changes only the frame rate (50 Hz) and the `0x6ff9` readback in MAME.
- **NV RAM** is the top 4 KB of internal RAM. Saved boards start with all `0xff`, except the one
  with `0x00`.
- **2× clock:** three boards (two plain-ROM boards and the music console) run the CPU at
  42.95 MHz. MAME suspects they really use newer chips without needing the new opcodes. The sound
  clock stays at 21.477 MHz.
- **The default tempo of `0x40` instead of `0x80`** on the karaoke and music consoles is a MAME
  hack (section 7).
- MAME patches one cartridge console's ROM on reset to get past a check it fails. That is a hack,
  not hardware.
- MAME hard-codes input answers by program counter on one card-scanner board. That board is an
  XaviX 2000 set, so it isn't counted here.
- The XaviX 2000 and 2002 sets live in separate driver files and aren't in the counts above.

---

## 10. Known gaps and MAME uncertainties

1. **Where the far-call bank byte is stored.** MAME uses a hidden 256-byte stack for the original
   chip and the normal stack for later chips, by trial and error. Interrupt entry forcing code
   bank 0 is also inferred. If either is wrong, programs that edit the stack or nest far calls
   inside interrupts will break.
2. **Timing in general.** The CPU cycle counts are MAME's NMOS model plus guesses for CALLF/RETF.
   The frame is 256 lines in MAME with no real line length, and the PAL clock is unknown. The raster
   IRQ X units, DMA duration and CPU stalls, the multiply delay and the ADC conversion time are all
   unknown or instant in MAME.
3. **Sprite X high bit and sprite priority.** MAME switches the ninth X bit on from the first write
   to `0x6400`–`0x64ff`, a hack. Sprite-to-sprite priority is wrong either way round, and per-line
   limits are unknown.
4. **Sound behaviour.**
   - The reset tempo is a per-console hack instead of 0.
   - The pitch slide, the loop-address − 1 fudge, the envelope pointer write-back, the gain
     constants and the noise LFSR are fitted or guessed.
   - Wave mode 0 (the RAM wavetable) isn't emulated at all.
5. **Video corner cases.**
   - The palette-to-RGB conversion is an approximation.
   - The 8 × 16 tile size is a guess.
   - Later inline-header bytes aren't decoded.
   - Many tile and sprite mode values aren't handled.
   - Taking the map low byte as 0 when reg 0 is 0 is an assumption.
   - The arena offsets are tuned by eye.
   - Bit 6 of `0x6fea` is faked.
   - The colour-mix and TV-static registers do nothing.
   - The text-array patterns are inferred.
6. **Timer semantics.** The count direction, what happens after underflow (MAME stops it), the
   meaning of control bit 1 and whether the prescaler follows a doubled CPU clock are all
   uncertain.
7. **ADC.** There is no conversion IRQ, the busy flag reads random and the control bits beyond the
   channel select are unknown.
8. **The meaning of the top address bit** (banks `0x80`+) beyond "ROM only, low 32 KB visible".
   MAME also doesn't know the bus-control registers `0x7900`–`0x7902`, the slot register `0x7810`,
   the sleep control at `0x7b82` or the second light-gun port at `0x7b18`.
9. **Undocumented NMOS opcodes and decimal mode.** Both are kept as stock NMOS in MAME without
   evidence either way.
10. **Open-bus values and unmapped reads.** These are unknown. MAME returns 0 for video reads of
    unmapped low-bus areas.
