# Elan TV-game SoCs: hardware behaviour notes (EU3A05, EU3A13, EU3A14, EP3A19A)

Source: what MAME 0.289 does (tvgames/elan_eu3a05, elan_eu3a14, elan_ep3a19a, and the
machine/elan_* devices). These notes describe behaviour only, in my own words and tables.
None of MAME's code is reproduced. Where MAME guesses, hacks or contradicts itself, it says
so here and again in section 7. Sets are named by MAME set name, not by game title.

Conventions: `$xxxx` is a CPU (16-bit) address. `ext:$xxxxxx` is an address on the SoC's
24-bit external bus (ROM, external RAM). "Level n" is a custom-interrupt number (section 1.4).
"Unmapped" means MAME gives nothing there: reads return $00 and writes are dropped.

---------------------------------------------------------------------------------------------

## 0. Family overview

| Chip | Video block | Sys block | Palette | Sprite RAM | Tile RAM | Fixed $E000 window | Bank regs |
|---|---|---|---|---|---|---|---|
| EU3A05 | "eu3a05vid" at $5020 | regs $5000-$501F (DMA 16-bit dest/len) | 256 entries, $4800-$49FF | $3E00-$3FFF (fixed) | $0600+ (fixed) | ext:$3F8000-$3F9FFF | $500C hi, $500D lo (hi write latches) |
| EU3A13 | eu3a05vid, EU3A13 variant | as EU3A05, but a write to the low bank reg also latches | 256 | $1000-$11FF | $0200+ | ext:$000000-$001FFF | $500C/$500D |
| EU3A14 | its own "eu3a14vid" at $5100 | regs $5000-$501F (DMA 24-bit dest/len) | 512 entries, $4800-$4BFF | selected by $5150 (default per set) | $0200 + per-set base | ext:$000000-$001FFF | $500C/$500D |
| EP3A19A | eu3a05vid, EU3A13 variant plus "basic scroll" | cut-down: bank $500C, DMA $500D-$5014, no int mask, no RNG, no PAL flag | 256 | $1000-$11FF | $0200+ | ext:$000000-$001FFF | $500C only (1 byte) |

All four share the same sound block (the eu3a05_a device) at $5080-$50BF and the same
palette-entry format (16-bit HSL).

MAME has no "EU3A13" SoC of its own. It makes it from EU3A05 with three changes: (a) the
EU3A13 video variant (tile RAM at $0200, sprite RAM at $1000, sprite pages, entry size set by a
vidctrl bit), (b) the EU3A13 sys variant (a write to the low bank register latches the bank),
(c) the fixed window at $E000 reads ext:$000000 instead of ext:$3F8000. Every EU3A13 machine
config also selects the "alternate timer" (level 1 instead of level 0), see 1.4.

---------------------------------------------------------------------------------------------

## 1. CPU, clocks, memory map, interrupts

### 1.1 CPU core

* All four use MAME's plain NMOS **m6502** core: documented opcodes, the stable undocumented
  ones MAME's m6502 implements, decimal mode as on the NMOS 6502. No added opcodes, no XaviX
  or DECO style changes, no opcode scrambling. (The SoC classes inherit m6502 directly. The
  opcode-space hook is only there for the debugger.)
* The only CPU-level quirk MAME adds: **at reset S is forced to $1FF** before the 6502 reset
  sequence runs. The reset sequence then does its usual three dummy stack decrements, so code
  begins with **S = $FC**. MAME's comment: without this, one rad_tetr program keeps its
  playfield at $0100-$01C7 and a clear routine there wipes the stack. MAME's default would
  have been S=$00 before the decrements. Real silicon is unknown.
* The reset vector is read normally from $FFFC/$FFFD, which is the fixed window (1.3).
* IRQ/BRK use the normal $FFFE/$FFFF from the fixed window. MAME never asserts the IRQ line.
  Its comment notes that code in airblsjs uses BRK, which is why custom interrupts are not
  routed through IRQ.
* NMI: **$FFFA/$FFFB never read ROM.** See 1.4.

### 1.2 Clocks and screen timing (as MAME configures them)

| Config family | CPU clock | Refresh | Note |
|---|---|---|---|
| EU3A05 / EU3A13 (NTSC and PAL configs alike) | 21.28137 MHz / 8 = **2.660171 MHz** | 60 Hz (PAL configs 50 Hz) | MAME: "wrong, this is the PAL clock". Real PAL units have a 21.28137 MHz crystal. NTSC crystal unknown. The /8 was picked so game logic speed matches video of hardware. |
| EU3A14 (NTSC and PAL) | 21.477272 MHz / 2 = **10.738636 MHz** | 60 / 50 Hz | Board crystal marked 21.47727. PAL clock: "TODO, clocks differ too". |
| EP3A19A default | 21.477272 MHz / 8 = **2.684659 MHz** | 60 Hz | MAME: "very unlikely to be /8". |
| EP3A19A "2mb_pal_fast" (lexiig10) | **26.601712 MHz, no divider** | 50 Hz | About 10x the other configs. MAME: one game in the set crashes when dropping pieces at even slightly lower clocks, while another runs far too fast. |

Screen (every config): raster, total 256 x 256, **visible 256 x 224** (x 0-255, y 0-223).
MAME uses its "old style" vblank of 2500 us. Vblank begins when the beam reaches line 224.
MAME composes the whole picture once per frame from the register state at that moment, so it
does no mid-frame register raster tricks. The split and row-scroll registers below are the only
per-line effects.

MAME adds no wait states, DMA stalls or video contention. Its comments suspect the real
chips stall the CPU (slow ROM, DMA), which is why the effective clock is so low.

### 1.3 CPU memory maps

#### EU3A05 and EU3A13

| CPU range | Contents |
|---|---|
| $0000-$3FFF | Internal RAM, 16 KB (zero page, stack, tilemap RAM, sprite list all live here) |
| $4000-$47FF | unmapped |
| $4800-$49FF | Palette RAM, 256 entries x 2 bytes (2.2) |
| $4A00-$4FFF | unmapped |
| $5000-$501F | System block (2.1) |
| $5020-$503F | Video registers (3.1) |
| $5040-$5046 | GPIO (5) |
| $5047 | unmapped |
| $5048-$504A | write-only, "unknown GPIO" (logged, no effect) |
| $504B-$505F | unmapped |
| $5060-$506D | plain RAM (MAME: read and written by one falling-block game, maybe ADC) |
| $506E-$507F | unmapped |
| $5080-$50BF | Sound (4) |
| $50C0-$5FFF | unmapped |
| $6000-$DFFF | **Banked window**, 32 KB: ext:(bank x $8000 + (addr - $6000)). Reads and writes both go to the external bus (writes only matter where ext RAM exists). |
| $E000-$FFFF | **Fixed window**, read-only. EU3A05: ext:$3F8000 + (addr - $E000). EU3A13: ext:$000000 + (addr - $E000). |
| $FFFA-$FFFB | overridden: custom NMI vector (1.4) |

Note: the fixed window on EU3A05 is the **first** 8 KB of 32 KB bank $7F (ext:$3F8000-$3F9FFF),
not the last 8 KB of the 4 MB space. With ROM mirroring, a 1 MB ROM's offset $0F8000 (2 MB:
$1F8000) shows at $E000.

#### EU3A14

| CPU range | Contents |
|---|---|
| $0000-$3FFF | Internal RAM, 16 KB |
| $4000-$47FF | unmapped |
| $4800-$4BFF | Palette RAM, **512** entries x 2 bytes |
| $4C00-$4FFF | unmapped |
| $5000-$501F | System block (same common registers as EU3A05, DMA differs: 2.1) |
| $5020-$503F | unmapped (no EU3A05-style video here) |
| $5040 | Port A direction (write only, reads 0) |
| $5041 | Port A data (r/w) |
| $5042 | Port B direction (write only) |
| $5043 | Port B data |
| $5044 | Port C direction (write only) |
| $5045 | Port C data |
| $5046-$5048 | writes ignored |
| $5049-$507F | unmapped (MAME notes $5060-$506E are touched at startup by rad_foot, "adc?") |
| $5080-$50BF | Sound (4) |
| $50C0-$50FF | unmapped |
| $5100-$517F | Video registers (3.4) |
| $5180-$5FFF | unmapped |
| $6000-$DFFF | Banked window: ext:(bank x $8000 + offset) |
| $E000-$FFFF | Fixed window: ext:$000000-$001FFF |
| $FFFA-$FFFB | overridden: custom NMI vector |

#### EP3A19A

| CPU range | Contents |
|---|---|
| $0000-$3FFF | RAM |
| $4800-$49FF | Palette, 256 entries |
| $5000-$5014 | System block, cut-down (2.1) |
| $5015-$501F | unmapped |
| $5020-$503F | Video (eu3a05vid, EU3A13 variant plus basic-scroll) |
| $5040-$5046 | GPIO (same as EU3A05) |
| $5048-$504A, $5060-$506D | **not** mapped (unlike EU3A05) |
| $5080-$50BF | Sound |
| $6000-$DFFF | Banked window |
| $E000-$FFFF | Fixed window: ext:$000000-$001FFF |
| $FFFA-$FFFB | always read as **$FFD4** (hard-wired, 1.4) |

#### External bus

24-bit, byte-wide, little-endian. ROM is mapped at ext:$000000 and mirrored through the rest of
the 16 MB space (4.6 lists the mirror per config). Some configs place 64 KB of external RAM at
ext:$400000 and/or ext:$800000, and that RAM wins over the ROM mirror there. The CPU reaches the
external bus only through the bank window, the fixed window, DMA, the video fetches and the
sound fetches.

#### ROM banking

* Bank number = (bank_hi << 8) | bank_lo, 16 bits. Window base = bank x $8000, giving
  ext addresses up to 24 bits. Bits above 23 fall off.
* `$500C` = **bank_hi**, `$500D` = **bank_lo** (EU3A05, EU3A13, EU3A14). Both read back.
* EU3A05 and EU3A14: writing `$500C` latches a new bank from (written hi, stored lo). Writing
  `$500D` only stores lo, and the window does not move until `$500C` is written.
* EU3A13: writing `$500D` also latches straight away (one rad_ftet program writes only the
  low byte, while rad_sinv's line-drawing game needs the EU3A05 behaviour). MAME guesses this
  is a chip difference.
* EP3A19A: only `$500C`, which is **bank_lo**. A write latches immediately and hi stays 0, so
  the reachable range is 256 x 32 KB = 8 MB. A read returns lo. (MAME's sys block on this chip
  has no $500D.)
* Reset: lo = $7F, hi = $00, and the bank is latched as **$007F** (window = ext:$3F8000) on
  every chip. (The EU3A14 SoC sets bank 1 first, but the sys block reset that runs after it
  overrides that with $7F.)

### 1.4 Interrupts (EU3A05, EU3A13, EU3A14)

MAME models a 16-level "custom interrupt" controller on top of the 6502 **NMI**:

* **Mask:** 16 bits = (`$5007` << 8) | `$5008`. Bit n enables level n. Both read back.
  Reset: both $00.
* **Raising level n:** if mask bit n is set, the controller loads its vector register with
  **$FFB0 + 4n** and pulses NMI (edge). If the bit is clear the event is **dropped**. There is
  no pending latch, no status register and no acknowledge.
* **The vector:** while the controller is active, CPU reads of $FFFA/$FFFB return that register
  (low byte at $FFFA). The CPU therefore **jumps to $FFB0 + 4n itself**. The ROM keeps a table
  of 4-byte code slots at $FFB0-$FFEF, each normally a `JMP abs` or an `RTI` (MAME's comments
  list such tables for several sets). The ROM's own NMI vector bytes are never seen. Before the
  first custom interrupt, $FFFA/$FFFB read $0000.
* Handlers end with RTI. Nothing has to be cleared.

| Level | Mask bit | Slot | Source in MAME |
|---|---|---|---|
| 0 | $5008.0 | $FFB0 | periodic timer (default) |
| 1 | $5008.1 | $FFB4 | periodic timer when the config picks "alt timer" (all EU3A13 configs, buzztime) |
| 2-7 | $5008.2-7 | $FFB8-$FFCC | sound channel 0-5 finished (EU3A14 only; on EU3A05/EU3A13 MAME leaves these disconnected) |
| 8 | $5007.0 | $FFD0 | - |
| 9 | $5007.1 | $FFD4 | **vblank**, once per frame when the beam reaches line 224 |
| 10, 11 | $5007.2-3 | $FFD8, $FFDC | - |
| 12 | $5007.4 | $FFE0 | EU3A14 "adc" config only: fired on scanline 20 (MAME stands in for vertical trackball pulses) |
| 13 | $5007.5 | $FFE4 | EU3A14 "adc" config only: fired on scanline 40 (horizontal trackball pulses) |
| 14, 15 | $5007.6-7 | $FFE8, $FFEC | - |

MAME's reading of the mask bits from game code: $5007 = `--ee --v-` (v = vblank, e = "event",
the trackball on rad_gtg), $5008 = `ssss ss-t` (s = sound channels, t = fast object-movement
timer).

**Periodic timer:** a free-running MAME timer. The first tick comes 1/4096 s after reset, then
one every **1/2048 s (2048 Hz)**, unrelated to the frame. Each tick raises level 0 (or level 1
with "alt timer"). The EU3A14 "bb3" configs turn it off completely. No register controls it:
the rate, enable and level are all MAME guesses (see 7). MAME's comment: one airblsjs program
needs a fast timer (or hblank) on level 0 to move objects in its pseudo-3D stages, and rad_bb3
unmasks the level before its RAM jump pointers are set, hence "bb3" disables it.

**Sound-end interrupt:** when channel c runs out (4.3) and `$50A9` bit c is set, level 2+c is
raised, subject to the mask as usual. Only the EU3A14 SoC connects this. On EU3A05 it was
disconnected because a looping select sound misbehaved in rad_tetr.

### 1.5 Interrupts on EP3A19A

* No mask registers exist ($5007/$5008 are unmapped).
* At vblank start (line 224) the driver pulses NMI directly, every frame, unmaskable.
* $FFFA/$FFFB always read **$D4, $FF**, so the CPU jumps to **$FFD4**, the same slot EU3A05 uses
  for vblank level 9. The hard-wired override hides the real ROM bytes there, and MAME notes it
  makes the games' hidden ROM checksum fail.
* The common sys block's 2048 Hz timer still runs internally, but with no mask register it can
  never fire.

---------------------------------------------------------------------------------------------

## 2. System registers

### 2.1 System block, $5000-$501F

Common to EU3A05, EU3A13 and EU3A14 (offsets $00-$0E):

| Addr | R/W | Behaviour in MAME |
|---|---|---|
| $5000 | r/w | plain storage byte |
| $5001 | r/w | plain storage byte |
| $5002 | - | unmapped |
| $5003 | r | **random byte** (fresh on every read). MAME's comment: games mask it with $0F/$01/$03, it decides whether shots hit in one rad_sinv game, probably an RNG or a crude counter. |
| $5004 | r/w | storage |
| $5005 | - | unmapped |
| $5006 | r/w | storage (rad_bb3 clears its low nibble, then bits 4-6, as if acknowledging something) |
| $5007 | r/w | interrupt mask, high byte (levels 8-15) |
| $5008 | r/w | interrupt mask, low byte (levels 0-7) |
| $5009 | r | **random byte**. rad_hnt3 polls it at startup. rad_bb3 clears bits 4 and 5 by read-modify-write, as if 1 to 0 were an acknowledge. Writes are dropped. |
| $500A | r/w | storage |
| $500B | r | **region pin**: $FF = NTSC, $00 = PAL. Writes are only logged (meaning unknown). |
| $500C | r/w | bank_hi (1.3) |
| $500D | r/w | bank_lo (1.3) |
| $500E | - | unmapped |

**EU3A05/EU3A13 DMA ($500F-$5016):**

| Addr | Meaning |
|---|---|
| $500F, $5010, $5011 | source, ext bus, 24-bit little-endian |
| $5012, $5013 | destination, **CPU** address, 16-bit LE |
| $5014, $5015 | length in bytes, 16-bit LE |
| $5016 | trigger. Write any **nonzero** value: MAME copies `length` bytes at once, reading ext:(src+i) and writing CPU (dest+i) through the full CPU map, so RAM, palette and registers can all be targets. A zero write does nothing. Reads return $00 ("busy" never set). The parameter registers are left unchanged. |

$5017-$501F are unmapped.

**EU3A14 DMA ($500F-$5018):**

| Addr | Meaning |
|---|---|
| $500F-$5011 | source, ext bus, 24-bit LE |
| $5012-$5014 | destination, 24-bit LE, applied to the 16-bit CPU space (only the low 16 bits matter) |
| $5015-$5017 | length, 24-bit LE |
| $5018 | trigger. **Only the value $08 does the copy** (same instant byte copy, ext to CPU space). Any other value is logged as "unknown DMA trigger" and nothing happens. Reads return $00. Parameters unchanged. |

$5019 and $501A: not mapped, but MAME notes startup writes of $46/$22/$09 to $5019 and
$01/$03/$02 to $501A depending on the set (meaning unknown).

**EP3A19A system block ($5000-$5014)** (no common registers: $5000-$500B are all unmapped, so
there is no RNG, no PAL flag and no int mask):

| Addr | Meaning |
|---|---|
| $500C | bank (bank_lo, 1.3) |
| $500D-$500F | DMA source, ext, 24-bit LE |
| $5010-$5011 | DMA destination, CPU, 16-bit LE |
| $5012-$5013 | DMA length, 16-bit LE |
| $5014 | trigger: any nonzero value copies at once. **Afterwards** the source registers hold src+len, the destination registers hold (dest+len) & $FFFF, and the length registers are **cleared to 0**. Reads return 0. |

### 2.2 Palette RAM

Byte-addressed. Entry n occupies bytes 2n (high byte) and 2n+1 (low byte), so the 16-bit word
is **big-endian**. Every byte write recomputes entry n's colour at once. Reads return the
stored bytes. (Format and colour formula: 3.0.)

### 2.3 Timers, RNG, ADC

* Timer: only MAME's fixed 2048 Hz timer (1.4). No programmable timer registers are modelled.
* RNG: $5003 and $5009 both return MAME's random number generator (no algorithm known).
* ADC: none. EU3A05 has plain RAM at $5060-$506D, which MAME suspects is ADC related. MAME's
  comment on rad_tetr: the program keeps ADC0 and ADC1 values in RAM $A0/$A1 and seems to read
  player 2 by serial or ADC. EU3A14's "adc" config fakes trackball pulses as levels 12/13 on
  fixed scanlines, while the game reads direction bits from port C (5).

---------------------------------------------------------------------------------------------

## 3. Video

### 3.0 Colour format (all chips)

16-bit entry, bits:

| Bits | Field |
|---|---|
| 15-11 | L, lightness 0-31 |
| 10-8 | S, saturation 0-7 |
| 7-5 | unused |
| 4-0 | H, hue 0-31 |

MAME converts each entry with a standard HSL to RGB step:

* l = L/31, s = S/7, h = H/24. Since H can reach 31, h can go past 1.0 (up to about 1.29).
* If s = 0: R = G = B = l.
* Otherwise q = l x (1+s) when l < 0.5, else q = l + s - l x s. Then p = 2l - q.
* Each channel uses the helper f(t): first bring t into range by adding 1 if t < 0 or
  subtracting 1 if t > 1 (once only). Then f = p + (q-p) x 6t if t < 1/6; f = q if t < 1/2;
  f = p + (q-p) x (2/3 - t) x 6 if t < 2/3; otherwise f = p.
* R = f(h + 1/3), G = f(h), B = f(h - 1/3).
* Each channel's 8-bit value = trunc(value x 255).

A 64K-entry lookup table built from this formula reproduces MAME exactly.

### 3.1 EU3A05-family video registers ($5020-$503F; EU3A05, EU3A13, EP3A19A)

| Addr | Name | Behaviour |
|---|---|---|
| $5020-$5026 | ? | plain storage (rad_sinv writes fixed values, rad_tetr leaves 0). No effect. |
| $5027 | **vidctrl** | see the bit table below. Reset $00. |
| $5028 | ? | storage, no effect |
| $5029 | tile gfx base, low | |
| $502A | tile gfx base, high | tile base = (hi<<8 \| lo) x $100 = ext byte address |
| $502B | sprite gfx base, low | |
| $502C | sprite gfx base, high | sprite base = (hi<<8 \| lo) x $100 |
| $502D | split position 0 | screen line |
| $502E | split position 1 | screen line |
| $502F/$5030 | X scroll A (16-bit LE) | |
| $5031/$5032 | Y scroll (16-bit LE) | |
| $5033/$5034 | X scroll B, split 1 | |
| $5035/$5036 | X scroll C, split 2 | |
| $5037 | ? | storage, no effect |
| $5038 | **sprite transparent pen** | sprite pixels equal to this byte are skipped. Reset $00. |
| $5039-$503F | - | reads $00, writes ignored |

Every register reads back what was written.

**vidctrl ($5027):** `B t b - - - w h`

| Bit | Meaning in MAME |
|---|---|
| 7 (B) | EU3A13/EP3A19A: tilemap entry size, 1 = 4 bytes, 0 = 2 bytes. EU3A05: ignored (always 4 bytes), though some EU3A05 games toggle it. |
| 6 (t) | tile size: 1 = 16x16, 0 = 8x8 |
| 5 (b) | bit depth: 1 = 4bpp, 0 = 8bpp |
| 4-2 | unused |
| 1 (w) | 0 = tilemap two pages wide |
| 0 (h) | 0 = tilemap two pages high. **Careful:** MAME's comment swaps the names of bits 0 and 1, but its code works as the page table below. |

Values MAME saw in games: $C3 (8bpp 16x16), $E3 (4bpp 16x16), $83 (8bpp 8x8), $02 and $03
(8bpp 8x8), $00 (pseudo-3D stages).

### 3.2 EU3A05-family tilemap (one layer)

**Fixed RAM locations** (no register selects these in MAME):

| Chip | Tilemap RAM base | Sprite list |
|---|---|---|
| EU3A05 | $0600 | $3E00-$3FFF |
| EU3A13, EP3A19A | $0200 | $1000-$11FF |

Any fetch at $4000 or above (base + offset) reads 0.

**Page geometry.** One page is always 256x224 pixels:

* 8x8 tiles: page = 32 x 28 tiles.
* 16x16 tiles: page = 16 x 14 tiles.

Pages sit one after another in RAM, each pagew x pageh entries, row-major inside a page.

| vidctrl & 3 | Layout | Page order |
|---|---|---|
| 0 | 2 x 2 pages | 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right |
| 1 | 2 wide x 1 high | 0 left, 1 right |
| 2 | 1 wide x 2 high | 0 top, 1 bottom |
| 3 | 1 x 1 | 0 |

Tilemap size in tiles = layout pages x page tiles in each axis. Coordinates **wrap** modulo the
tilemap size, on both axes.

**Entry index** for tilemap tile column X and row Y (both already wrapped): page from the
layout table (X < pagew picks the left page, Y < pageh the top page), then
index = page x pagew x pageh + (Y mod pageh) x pagew + (X mod pagew).

**Entry format** at RAM base + index x entry size:

| Byte | Content |
|---|---|
| 0, 1 | tile number, 16-bit LE |
| 2 | attr: bits 7-4 colour, bits 3-0 priority (only 4-byte entries) |
| 3 | "unk2" (only 4-byte entries). MAME reads it but uses it only in the hack below. |

With 2-byte entries, attr = 0 and unk2 = 0.

MAME hack: if unk2 == $07, attr is forced to 0 (for some rad_sinv title screens that set attr
$3F).

**Priority:** tile priority = attr & $0F. Tiles with priority **$F** are "high": they are drawn
in a second pass after the sprites. All other tiles are drawn in the first pass, before the
sprites. (MAME marks this "likely wrong".)

**Tile pixel address.** Graphics are laid out as "texture pages" of lines, 256 bytes per line
in 8bpp and 128 bytes per line in 4bpp. A tile is a block inside that sheet. With T = tile
number, base = tile gfx base x $100 (ext), r = row in tile, c = pixel in row:

| Mode | Tiles per sheet line | Byte address of row r |
|---|---|---|
| 8bpp 8x8 | 32 | base + (T mod 32) x 8 + (T div 32) x 2048 + r x 256 (+ c) |
| 8bpp 16x16 | 16 | base + (T mod 16) x 16 + (T div 16) x 4096 + r x 256 (+ c) |
| 4bpp 16x16 | 16 | base + (T mod 16) x 8 + (T div 16) x 2048 + r x 128 (+ c/2) |
| 4bpp 8x8 | 32 | **broken in MAME** (its comment says the mode is not handled). Its formula gives base + ((T mod 32) div 2) x 8 + (T div 32) x 1024 + r x 128, reading 4 bytes, so odd tile numbers repeat the even ones. The natural layout would be base + (T mod 32) x 4 + (T div 32) x 1024 + r x 128 (+ c/2). No set uses this mode yet. |

* 4bpp pixel order: high nibble = left pixel.
* No per-tile flip on this chip.
* The ext address goes out on the 24-bit bus with mirroring. MAME notes everything points into
  the 3-4 MB region, like the banking, and rad_tetr sets addresses for the low 1 MB and relies
  on the mirror.

**Tile colour (tiles are opaque, no pen is transparent):**

* 4bpp: pen = nibble + (attr & $F0), so 16 palettes of 16.
* 8bpp: pen = (pixel + (attr & $70) x 2) & $FF, so attr bits 6-4 add 32 per step and bit 7
  is ignored.

**Scrolling** (per screen line L, 0-223):

* Source line = L + Yscroll (16-bit, unsigned), then wrapped through the tilemap.
  Tile row = source line >> 3 (8x8) or >> 4 (16x16). Line within tile = low 3 or 4 bits.
* X scroll for line L, from the splits: L < split0 uses X scroll A ($502F); otherwise
  L < split1 uses X scroll B ($5033); otherwise X scroll C ($5035). **With both splits at
  their reset value 0, every line uses X scroll C ($5035/$5036).** MAME needs this for the
  airblsjs scrolling stages and says the exact enable conditions are unclear.
* **EP3A19A** ("force basic scroll"): ignores the splits and always uses X scroll A ($502F).
  MAME needed that for the tvbg board-game sets, which disagree with the split logic.
* Coarse X = scroll >> 3 (or >> 4). Fine = scroll & 7 (or & 15). The line draws 33 (8x8) or
  17 (16x16) tile columns: column k is tilemap column (k + coarse) and lands at screen x
  k x size - fine. Pixels outside 0-255 are clipped.

### 3.3 EU3A05-family sprites

**List:** 64 entries x 8 bytes at the sprite-list address (3.2). **MAME walks it from entry 63
down to entry 0.**

| Byte | Content |
|---|---|
| +0 | flags: bit 7 enable; bit 5 double height (zoom Y x2); bit 4 double width (zoom X x2); bit 3 flip Y (MAME's guess, never seen used); bit 2 flip X; bit 1 height 16 (else 8); bit 0 width 16 (else 8) |
| +1 | Y position (screen line of the top row) |
| +2 | X position |
| +3 | attr: bits 7-4 colour, bits 3-0 priority |
| +4 | texture X start (0-255) |
| +5 | texture Y start (0-255) |
| +6 | bits 5-4 texture page (EU3A13/EP3A19A only), other bits unknown |
| +7 | unused by MAME ("sometimes set" in rad_sinv) |

**Skipped entries:** disabled (bit 7 clear) or **Y == $FF** (MAME's hack: rad_sinv parks the
player sprite at Y=255 before each life and it must not wrap into view).

**Size:** width = 8 or 16, doubled if bit 4 is set (so 8/16/32). Height likewise with bits 1
and 5.

**Graphics:** always 8bpp, read from a 256x256-byte sheet:

* sheet base = sprite gfx base x $100, plus page x $10000 on EU3A13/EP3A19A (page = byte 6
  bits 5-4). On EU3A05 the page bits are ignored. MAME: rad_sinv's menu and one of its games
  break with paging, while carlecfg needs it.
* For output pixel (xx, yy) in the sprite: sx = xx (or xx>>1 when double width), sy = yy (or
  yy>>1 when double height). Byte = sheet base + ((texY + sy) & $FF) x 256 + ((texX + sx) & $FF).
  The texture coordinates wrap inside the 64 KB sheet.

**Placement:** screen x = (X + xx) & $FF, or (X + width-1-xx) & $FF with flip X. Screen y =
(Y + yy) & $FF, or (Y + height-1-yy) & $FF with flip Y. **Both axes wrap at 256** (rows 224-255
are off-screen). MAME's comments note that real airblsjs hardware shows sprites wrapping on X
but **not** on Y (sprites clip at the top), so Y wrapping is probably wrong.

**Transparency:** a pixel is skipped when its byte equals the transparent pen ($5038).

**Colour:** col = attr & $F0, then if col bit 7 is set col = 0 (MAME's hack: a game-select
screen uses $FF, while the red UFO in rad_sinv needs real colour). Pen = (pixel +
(col & $70) x 2) & $FF.

**Priority between sprites:** key = (attr & $0F) XOR $0F, so attr priority $F gives key 0, the
strongest. Each frame a per-pixel priority buffer starts at $FF. A sprite pixel lands only if
key < buffer, and then the buffer takes the key. Since the walk goes 63 down to 0, at **equal
priority the higher-numbered entry wins**. MAME's comment: an entry later in the list with
attr $0F / byte6 $07 beats an earlier one with the same values, and a later one with attr $0E
/ byte6 $17 sits under $0F / $07.

**Clipping:** none apart from the 256-pixel wrap and the visible 224 lines.

### 3.3.1 EU3A05-family layer order (each frame)

1. Fill the frame with pen 0.
2. Clear the sprite priority buffer to $FF.
3. Tilemap pass 1: every tile whose priority is **not** $F, drawn opaque.
4. Sprites (3.3).
5. Tilemap pass 2: tiles with priority **$F**, drawn opaque, covering sprites.

Tile priority never touches the sprite priority buffer. Pen 0 shows only in cells skipped by
pass 1 that pass 2 then fills as well, so in practice almost never.

### 3.4 EU3A14 video registers ($5100-$517F)

| Addr | Name | Behaviour |
|---|---|---|
| $5100-$5106 | window | storage only. rad_hnt3 uses them for a window/highlight effect that MAME does not emulate. Observed: $5100 = $0F when the effect is on and $00 otherwise; $5101 = $0E; $5102 = $86; $5103 = left?; $5104 = top; $5105 = right?; $5106 = bottom. |
| $5107 | ? | storage. Written on screen transitions, maybe layer disables. |
| $5108 | ? | storage (rad_hnt3 keeps rewriting it, e.g. $04) |
| $5109 | ? | storage |
| $510A-$510F | - | reads $00, writes ignored |
| $5110 | tilecfg0 | `b - a s ? - h h`: b (bit 7) = 4-byte entries; s (bit 4) = 8x8 tiles (else 16x16); a (bit 5) set whenever tilemaps are in use; bits 1-0 = page layout (below) |
| $5111 | tilecfg1 | palette/priority byte for the ROM layer (format below) |
| $5112 | tilecfg2 | bits 2-0 = bpp (0 means 8) |
| $5113 | tilecfg3 | storage, unused (maybe more gfx base) |
| $5114 | tilecfg4 | ROM-layer gfx base, low |
| $5115 | tilecfg5 | ROM-layer gfx base, high. base x $100 = ext address |
| $5116 | rowscrollcfg0 | storage |
| $5117 | rowscrollcfg1 | **== $01** turns on the split X scroll (MAME's guess, from rad_hnt3) |
| $5118-$5119 | - | |
| $511A-$511E | split lines 0-4 | screen lines |
| $511F-$5120 | - | |
| $5121/$5122 | X scroll (16-bit LE) | |
| $5123/$5124 | Y scroll (16-bit LE) | |
| $5125/$5126 | split X scroll 0 | |
| $5127/$5128 | split X scroll 1 | |
| $5129/$512A | split X scroll 2 | |
| $512B/$512C | split X scroll 3 | |
| $512D-$513F | - | |
| $5140 | ramtilecfg0 | bit 7 = RAM tile layer on; bit 4 = 8x8 (else 16x16) |
| $5141 | ramtilecfg1 | palette/priority byte for the RAM layer |
| $5142 | ramtilecfg2 | bits 2-0 = bpp (0 means 8) |
| $5143-$5144 | ramtilecfg3-4 | storage |
| $5145 | ramtilecfg5 | MAME hack: **$06** moves the RAM layer's map to $3980 |
| $5146-$5147 | - | |
| $5148-$514B | ? | storage (rad_hnt3 writes 0) |
| $514C-$514F | - | |
| $5150 | sprite list address | list at CPU **value x $200** |
| $5151/$5152 | sprite gfx base (16-bit LE) | |
| $5153 | ? | storage (written at startup) |
| $5154-$517F | - | |

Reset: everything $00, except $5150, which takes the set's default (6). Two sets (rad_foot,
tsbuzz) never write $5150.

**Palette/priority byte** (tilecfg1, ramtilecfg1, sprite byte +3, 4-byte tile byte +2):
`p p p p P z z z`

* palette (5 bits) = (P << 4) | pppp, then palette offset = palette x 16 (0-$1F0).
* priority = zzz (0-7).

### 3.5 EU3A14 ROM tile layer

* **Tilemap RAM:** CPU $0200 + tilerambase. tilerambase is a per-config constant: $0000 by
  default, $0800 for "altrambase" configs (giving $0200 or $0A00). Reads at $4000 or above
  return 0.
* **Page geometry:** 8x8 tiles give 32 x 28 tiles per page. 16x16 tiles give 16 x 14. Bytes
  per page = tiles x 2, or tiles x 4 with 4-byte entries: 8x8 = $700 ($E00), 16x16 = $1C0
  ($380). Pages follow one another. Each page is drawn row-major, pagew entries per row.
* **Entry:** 2-byte = tile number, 16-bit LE. The layer's palette, priority and bpp come from
  $5111/$5112. 4-byte = tile number (bytes 0-1), then byte 2 = palette/priority byte for this
  tile, byte 3 bits 2-0 = bpp for this tile (0 means 8). MAME notes byte 3 bit 2 is set in both
  cases seen and calls this mode "not yet correct".
* **Layout** (tilecfg0 bits 1-0). Page size Wp x Hp pixels = 256 x 224 at both tile sizes:

| Mode | Pages drawn at | Wrap period X / Y |
|---|---|---|
| 0 | page0 (0,0), page1 (Wp,0), page2 (0,Hp), page3 (Wp,Hp) | 2Wp / 2Hp |
| 1 | page0 (0,0), page1 (Wp,0) | 2Wp / Hp |
| 3 | page0 (0,0), then the RAM tile layer (3.6) | Wp / Hp |
| 2 | nothing drawn ("unknown config", maybe 1 wide x 2 high) | - |

  MAME draws each page at its position, plus one copy shifted +1 period in X, one shifted +1
  period in Y, and one shifted in both. With scroll inside 0..period this behaves like wrapping.
  Scroll values outside that range (or negative ones) leave gaps.
* **Scroll:** Y scroll is subtracted from every page's Y position. X scroll is taken **per
  screen line** of the pixel being drawn and subtracted from its X position. Lines outside
  0-223 get 0. Per-line X: when $5117 == $01, lines below split0 use the main X scroll,
  lines below split1 use split scroll 0, then split1 to split2 use split scroll 1, split2 to
  split3 use split scroll 2, split3 to split4 use split scroll 3, and lines past split4 get
  **0**. Otherwise every line uses the main X scroll ($5121).
* **Tile graphics** (ext address, masked with $7FFFFF). base = gfx base x $100. Tiles are
  linear, row-major, rows packed back to back:

| bpp | size | bytes per tile | bytes per row |
|---|---|---|---|
| 8 | 8x8 | 64 | 8 |
| 8 | 16x16 | 256 | 16 |
| 4 | 8x8 | 32 | 4 |
| 4 | 16x16 | 128 | 8 |
| 2 | either | **64** (laid out as 16x16 2bpp, even in 8x8 mode) | size/4 |
| 1, 3, 5, 6, 7 | - | not drawn (MAME pops a message) | |

  Byte address = base + tile x (bytes per tile) + row x (bytes per row) + byte in row.
  Pixel order: 4bpp high nibble first. 2bpp bits 7-6 first, then 5-4, 3-2, 1-0.
* **No flip** on background tiles. MAME passes zero for both flips.
* **Colour:** 8bpp gives pen = pixel | (palette offset & $100), so only bit P picks one of two
  256-colour halves. 4bpp gives pen = nibble | palette offset. 2bpp gives pen = 2-bit value |
  palette offset.
* **Transparency:** in 8bpp and 4bpp, a zero pixel is transparent. 2bpp in MAME tests the top
  two bits of the **whole byte** for all four pixels: if the leftmost pixel of a byte is 0, all
  four are skipped, otherwise all four are drawn, zeros included (pen = palette offset | 0).
  This looks like a MAME bug.
* **Priority:** shared per-pixel buffer, cleared to **0** each frame. A tile pixel lands if
  buffer <= its priority (0-7), and then the buffer takes that priority. Later draws win ties.

### 3.6 EU3A14 RAM tile layer

* Drawn only in tilecfg0 layout mode 3, after the ROM page, and only when **$5140 bit 7** is
  set. MAME itself calls this register use "questionable".
* Tile size from $5140 bit 4 (8x8 page 32x28, else 16x16 page 16x14). bpp from $5142, palette
  and priority from $5141. Always 2-byte entries.
* Map: CPU $0200 + tilerambase + $0700, $700 bytes long (so $0900 with tilerambase 0). Hack:
  when $5145 == $06 the map is at CPU **$3980** instead (one rad_hnt3 mode). MAME notes the map
  stays at that address even when the ROM layer is in 16x16 mode, so a base register probably
  exists.
* Tile graphics come from **CPU RAM**, at a fixed base of CPU **$2000**. Same per-tile sizes
  as 3.5 (a 2bpp tile = 64 bytes). Exactly: o = $1E00 + tile x (bytes per tile) + row x (bytes
  per row) + byte in row, and the byte is read at CPU $0200 + (o & $3FFF), giving 0 if that
  lands at $4000 or above. In practice that is CPU $2000 + tile x (bytes per tile) + ...
* No scroll (MAME: "has no scrolling? or never seen"). MAME draws it at (0,0), (Wp,0), (0,Hp)
  and (Wp,Hp), which leaves only the first copy on screen. With 16x16 tiles the $700-byte map
  holds 896 entries, so rows carry on below the page (off-screen).
* Same transparency, colour and priority rules as 3.5.

### 3.7 EU3A14 sprites

**List:** 256 entries x 8 bytes, at CPU ($5150 value) x $200 through +$7FF. **Drawn from entry 0
up to 255.**

| Byte | Content |
|---|---|
| +0 | bit 7 enable; bit 5 flip Y; bit 4 flip X; bits 3-2 height code; bits 1-0 width code; bit 6 unused |
| +1 | Y |
| +2 | X |
| +3 | palette/priority byte (3.4) |
| +4, +5 | "tile" (16-bit LE) |
| +6 | bits 7-3 tile bank; bits 2-0 bpp (0 means 8) |
| +7 | unused |

**Size:** width code 0-3 gives 8, 16, 32, 64 pixels. Height code 0-3 gives 8, 16, 32, 64
lines.

**Position:** sprites are placed by a point near their centre:

* left = X - width/2 - 2
* top = Y - height/2

(Same thing in MAME's own steps: subtract (2 x hcode - 4) then 4 from Y, and (4 x wcode - 4)
then 6 from X, where hcode = height/4 and wcode = width/8.) X and Y are bytes 0-255 and the
results can go negative, where they are clipped. There is no wrap.

**Graphics address** (ext, masked with $7FFFFF at fetch):

* word = tile + (byte6 >> 3) x $10000 + spritebase x $80, then byte address = word x 2.
  So the tile number counts 2-byte steps, the bank counts 128 KB steps and the sprite gfx base
  counts 256-byte steps.
* The sprite is stored linearly: each output row is width/8 chunks of 8 pixels, chunks back to
  back, rows back to back. A chunk is 8 bytes at 8bpp (and at bpp 5, 6 and 7), 4 bytes at 4bpp
  (and 3), 2 bytes at 2bpp, 1 byte at 1bpp. Chunk k (k = row x (width/8) + column) starts at
  byte address + k x (chunk bytes).

**Pixels:**

| bpp | Drawn as |
|---|---|
| 8 | one byte per pixel, pen = byte \| palette offset (**not** masked to 8 bits, so the palette offset ORs into the pixel's own bits) |
| 7 | one byte per pixel, only bits 6-0 used |
| 4 | high nibble = left pixel |
| 2 | bits 7-6 leftmost |
| 6, 5, 3, 1 | not drawn (MAME pops a message) |

* Transparency: a pixel whose masked value is 0 is skipped.
* **Flip X:** chunk order mirrors (chunk column c lands at (width/8 - 1 - c) x 8), the bytes
  inside a chunk are read in reverse, and the pixels inside each byte swap order.
* **Flip Y:** rows are output bottom-up. The data is still read top-down.
* **Priority:** shared with the background (3.5). A sprite pixel lands if buffer <= sprite
  priority, then the buffer takes the sprite priority. A later sprite therefore wins ties
  against earlier sprites and against background pixels of equal priority.
* Clipped to the visible 256x224.

### 3.8 EU3A14 layer order (each frame)

1. Fill with pen 0. Clear the priority buffer to 0.
2. ROM tile layer pages, in page order (0, 1, 2, 3), each with its wrap copies.
3. In layout mode 3: the RAM tile layer.
4. Sprites 0 to 255.

All ordering between layers comes from the priority buffer rules above.

---------------------------------------------------------------------------------------------

## 4. Sound (the eu3a05_a device, same in all four chips, $5080-$50BF)

### 4.1 Registers

| Addr | Meaning |
|---|---|
| $5080-$5091 | channel 0-5 start address, 3 bytes each (lo, mid, hi) at $5080 + 3c. 24-bit ext address. Reads back. |
| $5092-$50A3 | channel 0-5 length in **bytes**, 3 bytes each at $5092 + 3c. Reads back. |
| $50A4 | unknown, stores and reads back, no effect. (MAME's interrupt notes show handlers touching $50A4-$50A6 bits.) |
| $50A5 | **trigger**: for each set bit c (0-5), start channel c. Reading returns the last value written. Bits 6-7 are unexpected (logged). |
| $50A6 | volume, channels 0-3: 2 bits each, channel c at bits 2c+1..2c |
| $50A7 | volume, channels 4-5: bits 1-0 = channel 4, bits 3-2 = channel 5 (MAME's comment wrongly says "5,6") |
| $50A8 | status, read-only: bit c = 1 when channel c is **stopped**. Bits 7-6 always read 1. (batvgc tests bit 7.) |
| $50A9 | channel-end interrupt enable, bit c for channel c ("IRQ mask?" in MAME) |
| $50AA-$50BF | read $00, writes ignored |

Reset: addresses and lengths 0, all channels stopped ($3F), trigger 0, $50A6 = $FF, $50A7 = $0F
(full volume), $50A4 = 0, $50A9 = 0.

### 4.2 Start and stop

* Triggering a channel starts it only if it is **stopped** and its length is nonzero. Then the
  nibble position goes to 0, the decoder state is reset and the channel is marked playing.
  Triggering a playing channel does nothing (MAME's comment: one rad_gtg program re-triggers its
  title music over and over).
* There is **no way to stop a channel early** in MAME: no register clears the playing state.
  A channel stops only when its data runs out.

### 4.3 Playback

* **Output rate: 8000 Hz**, one mono stream. There is no pitch or rate register: every playing
  channel consumes **one 4-bit sample per output sample**, which is 4000 bytes per second.
* Sample format as MAME decodes it: **OKI/Dialogic-style 4-bit ADPCM**, the classic
  MSM5205/MSM6295 algorithm:
  * 49 step sizes, step(i) = floor(16 x 1.1^i).
  * Difference for nibble n: magnitude = step x b2 + step/2 x b1 + step/4 x b0 + step/8 (integer
    halving), where b2, b1, b0 are bits 2-0. Bit 3 makes it negative.
  * The signal accumulates and is clamped to -2048..2047 (12-bit).
  * The step index moves by -1, -1, -1, -1, +2, +4, +6, +8 for (n & 7) = 0-7, clamped 0-48.
  * The state resets to signal 0, index 0 on every start and every end.
  * **But** the device's header comment says the format is "not understood, it is not OKI
    ADPCM or IMA ADPCM, maybe something more basic". Treat this as unconfirmed.
* Nibble order: byte at start + (pos/2). An even pos takes the **high** nibble, an odd pos the
  low nibble.
* After each sample pos increases by 1. When pos >= length x 2: pos goes to 0, the decoder
  resets, the channel's stopped bit is set, and if `$50A9` bit c is set the channel-end event
  fires (level 2+c, EU3A14 only; 1.4).
* Fetches use the external bus with its mirroring and external RAM.

### 4.4 Volume and mixing

* Channel volume v = 0-3 from $50A6/$50A7. MAME's intended scaling is sample x v / 3, then
  x 16 (16-bit range).
* What MAME actually computes (worth knowing if you compare output): the 12-bit sample is
  stored as an unsigned 16-bit number, multiplied by v, divided by 3 as an integer, shifted left
  4 within 16 bits, read back as signed 16-bit, and then **$8000 is subtracted**. At v = 3 that
  gives 16 x sample - 32768. Each playing channel therefore adds a -32768 DC step, and at v = 1
  or 2 negative samples come out garbled. The sum over the 6 channels is then divided by
  32768 x 6.
* Recommended clean version: out = sum over playing channels of (sample x 16 x v / 3), divided
  by 6 x 32768, with no DC term.

---------------------------------------------------------------------------------------------

## 5. Inputs and GPIO

### 5.1 EU3A05 / EU3A13 / EP3A19A GPIO ($5040-$5046)

| Addr | Read | Write |
|---|---|---|
| $5040 | port A direction (as written) | port A direction |
| $5041 | **port A input** (IN0) | port A output (to the board) |
| $5042 | port B direction | port B direction |
| $5043 | **port B input** (IN1) | port B output |
| $5044 | port C direction | port C direction |
| $5045 | **port C input** (IN2) | port C output |
| $5046 | MAME indexes a non-existent "port 3 direction" (off the end of its array) | same |
| $5048-$504A | - | logged only (EU3A05/EU3A13 only) |

Direction registers are stored and read back but **ignored**. A data read always returns the
board's input byte, and a data write always goes to the board. Unconnected ports read $FF.

### 5.2 EU3A14 GPIO

$5041/$5043/$5045 = data ports A/B/C (IN0/IN1/IN2). $5040/$5042/$5044 = direction, write-only
and ignored. Writes to $5046-$5048 are dropped.

### 5.3 Polarity

Buttons are **active low** (pressed = 0) on every set except **rad_hnt3/rad_hnt3p**, which are
active high. Unused bits read 1 (MAME also defines many "Unknown" DIP bits that default to 1).
6.3 lists each set's bits.

### 5.4 Serial and odd inputs (from MAME comments)

* **buzztime**'s handset: the console raises $5043 bit 0, and the handset sends a byte on port A, bit 0 its clock and
  bit 1 the data, a bit at each change of the clock, the top one first and the clock's first change a rise. The byte
  is `aaabbbcc`: the player, the button (0-4 the answers, 5 and 6 two that step, 7 enter) and 2. The clock's speed isn't
  known; each level is held for 1 ms here. Only the first player's is connected.
* **The lock chip** (pvwwcas, sudelan, sudelan3, pvmil8, pvmilfin) is on port C: bit 0 its clock, 1 data to it, 2 data
  from it, 3 low resets it. The console sends 16 bits and takes 16 in, both low bit first, the chip's on a falling
  clock. The answer's top six bits are the top six of `(low + $49) ^ high` of the word sent *before*, and a wrong one
  stops the program in an endless loop, which MAME's three ROM patches skip. The low ten are buttons, high when down:
  up, down, left and right from bit 0, and on pvwwcas three more at 5 to 7. On the two quiz units they are the third
  and fourth players' answers, which aren't connected; the first two players' are on port A, high when down, and the
  two buttons all share on port C bits 4 and 5. The sudoku units have eight more on port B, of which 6 selects. Port
  C's outputs have to read back as written.
* **tsbuzz family**: the gloves and toys send messages on IN1 bit 2, 20 bits: $FD, a byte, and the sum of its two
  halves. The line changes at each bit's end and in a 1's middle too; a 1 is two waits of 1 to 3 of the 2048 Hz
  timer's ticks and a 0 one of 4 to 9. Ours are 2 and 6, after four more 1s to settle the reader. On spidtt, teentit
  and batvgc both halves are the same number: 8 both hands, 9 neither, A and B one hand, and 4 to 7 the same for the
  second player. tsbuzz takes 8 to B then 0 to 8, and only the equal pairs are sent here. The consoles also send such
  messages back, on port A bits 0 and 1, which nothing listens to. Bit 0 = start/pause (held at boot for test
  mode). Bit 1 = button (skips levels).
* **vjstarzd** reads its mat, and plays its music, in timer level 1's interrupt, and uses level 0 as well, so it gets
  both, half a period apart. Its level 12 sends bytes to a music chip on port C, which isn't here.
* **rad_gtg** trackball: the direction bits are IN2 bit 3 (Y) and bit 5 (X). The pulses come
  as levels 12/13 on scanlines 20/40 in the "adc" config.
* **rad_tetr**: player 2 is not read directly (serial or ADC, unknown).

---------------------------------------------------------------------------------------------

### 5.5 The light gun (radica_hnt3)

The set needs a tube television. $5176 and $5177 are where the beam passed the gun: a pixel and a line, both 24 more than
the picture's own. A shot is port B bit 0 falling, so the trigger's line rests high. The program then reads the two
registers in four frames running, averages them and takes off its calibration, which starts at $18 for each and which its
options screen sets from a shot at (128, 104). Port B bit 1 is the safety. A shot with it held still scored on the range.

## 6. Machine configs and sets

### 6.1 Machine configs

**EU3A05 driver (elan_eu3a05):**

| Config | Base | SoC | ROM / ext map | Region | Other changes |
|---|---|---|---|---|---|
| elan_eu3a05_4mb | - | EU3A05 | ROM 4 MB at ext:$000000-$3FFFFF, mirrored to $FFFFFF | NTSC, 60 Hz | vblank = level 9. IN0/IN1/IN2 on ports A/B/C. Clock 21.28137/8. |
| elan_eu3a05_1mb | 4mb | EU3A05 | 1 MB at ext:$000000, mirrored every 1 MB | NTSC | |
| elan_eu3a05_512kb | 4mb | EU3A05 | 512 KB, mirrored every 512 KB | NTSC | |
| elan_eu3a05_pal_4mb | 4mb | EU3A05 | 4 MB | **PAL** ($500B reads $00), 50 Hz | |
| elan_rad_sinv | 4mb | EU3A05 | 1 MB mirrored, **plus 64 KB RAM at ext:$400000-$40FFFF** (only ever cleared) **and 64 KB RAM at ext:$800000-$80FFFF** ("pixram": the line-drawing game points the **tile gfx base** here to get a bitmap layer). The RAM ranges win over the mirror. | NTSC | |
| elan_buzztime | 4mb | EU3A05 | 2 MB ROM at ext:$000000, mirrored once at $200000 (so to $3FFFFF), **64 KB RAM at ext:$800000-$80FFFF**. Higher addresses are open. | NTSC | **alt timer** (level 1). Port A read is random, port B write is logged. A 2 MB cartridge, if present, **replaces** the whole 2 MB ROM image. With no cartridge the 2 MB "bios" ROM is used. Only 2 MB carts are accepted. |
| pvwwcas | 4mb | EU3A05 | 2 MB, mirrored every 2 MB | **PAL**, 50 Hz | the lock chip on port C (5.4) |

**EU3A13 (in elan_eu3a05):**

| Config | Base | ROM | Region | Other |
|---|---|---|---|---|
| elan_eu3a13_1mb | - | 1 MB mirrored | NTSC 60 Hz | EU3A13 SoC, **alt timer** (MAME: carlecfg needs it, other EU3A13 games might not), vblank level 9, clock 21.28137/8 |
| elan_eu3a13_pal_1mb | eu3a13_1mb | 1 MB | PAL, 50 Hz | |
| elan_eu3a13_pal_2mb | eu3a13_pal_1mb | 2 MB mirrored | PAL | |

**EU3A14 driver (elan_eu3a14).** Base clock 21.477272/2. Sprite-list default = $5150 value
at reset. Tile RAM base = offset added to $0200.

| Config | Base | ROM map | Region | Sprite list default ($5150) | tilerambase | Timer | Extra |
|---|---|---|---|---|---|---|---|
| radica_eu3a14 | - | 4 MB, mirrored at $400000 (to $7FFFFF; the video masks addresses to 23 bits) | NTSC 60 Hz | $14 (list at $2800) | $0000 (tiles at $0200) | on, level 0 | |
| radica_eu3a14p | eu3a14 | 4 MB | PAL 50 Hz | $14 | $0000 | on | |
| radica_eu3a14_altrambase | eu3a14 | 4 MB | NTSC | $14 | **$0800** (tiles at $0A00) | on | |
| radica_eu3a14p_altrambase | eu3a14p | 4 MB | PAL | $14 | $0800 | on | |
| radica_eu3a14_altrambase_bb3 | altrambase | 4 MB | NTSC | $14 | $0800 | **off** | |
| radica_eu3a14p_altrambase_bb3 | p_altrambase | 4 MB | PAL | $14 | $0800 | **off** | |
| radica_eu3a14_altrambase_adc | altrambase | 4 MB | NTSC | $14 | $0800 | on | per-scanline callback: line 20 raises level 12, line 40 raises level 13 |
| radica_eu3a14_altspritebase | eu3a14 | **8 MB**, no mirror | NTSC | **$04** (list at $0800) | $0000 | on | |
| radica_eu3a14_altspritebase_bat | eu3a14 | 8 MB | NTSC | **$0C** (list at $1800) | $0000 | on | |

**EP3A19A driver (elan_ep3a19a).** NMI on every vblank, vector fixed at $FFD4.

| Config | Base | ROM | Clock | Refresh |
|---|---|---|---|---|
| elan_ep3a19a | - | 2 MB, mirrored every 2 MB | 21.477272/8 | 60 Hz |
| elan_ep3a19a_1mb | ep3a19a | 1 MB, mirrored every 1 MB | 21.477272/8 | 60 Hz |
| elan_ep3a19a_2mb_pal_fast | ep3a19a | 2 MB | **26.601712 MHz** (no divider) | 50 Hz (no PAL pin exists on this chip) |

### 6.2 Sets

Status abbreviations: NW = MACHINE_NOT_WORKING, IG = IMPERFECT_GRAPHICS, IS = IMPERFECT_SOUND.

**EU3A05**

| Set | Machine config | Input ports | Init | Status | ROM |
|---|---|---|---|---|---|
| rad_sinv | elan_rad_sinv | rad_sinv | none | IG \| IS (counts as working) | 1 MB |
| rad_tetr | elan_eu3a05_1mb | rad_tetr | none | NW | 1 MB |
| vjstarzd | elan_eu3a05_512kb | vjstarzd | none | NW | 512 KB (MAME is unsure whether the Elan makes the music) |
| airblsjs | elan_eu3a05_pal_4mb | airblsjs | none | NW | 4 MB, flagged BAD_DUMP (needs a verification pass) |
| buzztime | elan_buzztime | sudoku | none (machine_start copies cart or bios into the ROM region) | NW | 2 MB bios, plus a cart softlist |
| pvwwcas | pvwwcas | sudoku | init_pvwwcas | NW | 2 MB |
| bratzra | elan_eu3a05_1mb | rad_sinv | none | NW | 1 MB BAD_DUMP (seems to lack the game code, chip type unsure) |

**EU3A13**

| Set | Machine config | Input ports | Init | Status | ROM |
|---|---|---|---|---|---|
| sudelan3 | elan_eu3a13_1mb | sudoku | init_sudelan3 | NW | 1 MB |
| sudelan | elan_eu3a13_pal_1mb | sudoku | init_sudelan | NW | 1 MB (file is 2 MB, second half empty and ignored) |
| sudoku2p | elan_eu3a13_pal_1mb | sudoku2p | none | NW | 1 MB |
| rad_ftet | elan_eu3a13_1mb | rad_ftet | none | NW | 1 MB (EU3A13 confirmed by decap) |
| rad_ftetp | elan_eu3a13_pal_1mb | rad_ftet | none | NW | same ROM as rad_ftet |
| carlecfg | elan_eu3a13_1mb | carlecfg | none | NW | 1 MB |
| pvmil8 | elan_eu3a13_pal_2mb | sudoku | none | NW | 2 MB |
| pvmilfin | elan_eu3a13_pal_2mb | sudoku | none | NW | 2 MB |

**EU3A14** (all NW, no init functions)

| Set | Machine config | Input ports | ROM |
|---|---|---|---|
| rad_gtg | radica_eu3a14_altrambase_adc | rad_gtg | 4 MB |
| rad_rsg | radica_eu3a14_altrambase | rad_rsg | 4 MB |
| rad_rsgp | radica_eu3a14p_altrambase | rad_rsg | 4 MB (same as rad_rsg) |
| rad_rsgpa | radica_eu3a14p_altrambase | rad_rsg | 4 MB (multi-language) |
| rad_foot | radica_eu3a14p | radica_foot | 4 MB |
| rad_bb3 | radica_eu3a14_altrambase_bb3 | radica_bb3 | 4 MB |
| rad_bb3p | radica_eu3a14p_altrambase_bb3 | radica_bb3 | 4 MB |
| rad_hnt3 | radica_eu3a14 | radica_hnt3 | 4 MB |
| rad_hnt3p | radica_eu3a14p | radica_hnt3 | 4 MB |
| rad_bask | radica_eu3a14_altrambase | radica_bask | 4 MB |
| rad_baskp | radica_eu3a14p_altrambase | radica_bask | 4 MB |
| tsbuzz | radica_eu3a14_altspritebase | tsbuzz | 8 MB |
| batvgc | radica_eu3a14_altspritebase_bat | tsbuzz | 8 MB |
| spidtt | radica_eu3a14_altspritebase_bat | tsbuzz | 8 MB |
| teentit | radica_eu3a14_altspritebase_bat | tsbuzz | 8 MB |

**EP3A19A**

| Set | Machine config | Input ports | Init | Status |
|---|---|---|---|---|
| tvbg6a | elan_ep3a19a | tvbg_1button | init_tvbg | IG \| IS |
| tvbg6b | elan_ep3a19a | tvbg_1button | init_tvbg | IG \| IS |
| tvbg3a | elan_ep3a19a_1mb | tvbg_2button | init_tvbg | IG \| IS |
| tvbg3b | elan_ep3a19a_1mb | tvbg_2button | init_tvbg | IG \| IS |
| tvbg3c | elan_ep3a19a_1mb | tvbg_2button | init_tvbg | IG \| IS |
| lexiig10 | elan_ep3a19a_2mb_pal_fast | lexiig10 | none | NW \| IG \| IS (chip type not verified; an LCD MCU on the controller is not emulated) |

### 6.3 Input port maps (bit: function; all active low unless stated)

* **rad_sinv** IN0: 0 up, 1 down, 2 left, 3 right, 4 B1, 5 B2, 6 B3 (menu). IN1, IN2 unused.
* **rad_tetr** IN0: 1 B1 (anticlockwise), 2 B2 (clockwise), 3 left, 4 right, 5 down (also
  select). Others unused.
* **vjstarzd** IN0: 0-4 P1 pad buttons 1-5 (right, top, bottom-right, bottom-left, left), 5
  start, 6 unused, 7 select. IN1: 0-4 P2 pad buttons 1-5.
* **airblsjs** IN2: 0 up, 1 down, 2 left, 3 right, 4 pause, 5 start, 6 trigger, 7 missile.
  IN0, IN1 unused.
* **sudoku** (buzztime, pvwwcas, sudelan3, sudelan, pvmil8, pvmilfin): MAME does not
  know these controls; 5.4 has what they are.
* **sudoku2p** IN0 (P1) / IN1 (P2): 0-3 buttons 1-4, 4 up, 5 down, 6 left, 7 right.
* **rad_ftet** IN0 (P1) / IN2 (P2): 0 left, 1 right, 2 up, 3 down, 4 B1, 5 B2, 6 pause (B4),
  7 hold (B3). IN1 unused.
* **carlecfg** IN1: 0 start/pause, 1 select, 2 B1, 3 B2, 4 left, 5 right, 6 up (guess), 7
  down (guess).
* **eu3a14** base: all unknown.
* **tsbuzz**: IN1 0 start (test-mode hold), 1 B1, 2 the gloves' messages (5.4).
* **rad_gtg** IN0: 0 left, 1 right, 2 start, 3 B1 (back/backspin), 4-5 unknown, 6 up, 7 down.
  IN1 unknown. IN2: 3 "track Y" direction, 5 "track X" direction.
* **rad_rsg** IN0: 0 right, 1 left, 2 B1, 3 up, 4 down. Rest unknown. Test mode: MAME notes the
  game compares $5041 with $ED (left+down held).
* **radica_foot** IN0: 0 right, 1 left, 2 B1. Rest unknown.
* **radica_hnt3** (**active high**) IN0: 0 up, 1 down, 2 left, 3 right, 4 menu previous, 5 menu
  next, 6 menu select, 7 B4 (pause?). IN1: 0 fire, 1 safety (toggle), 2 fire alt. Rest unknown.
* **radica_bask** IN0: 0 right, 1 left, 2 B1. Rest unknown.
* **radica_bb3** IN0: 0 left, 1 right, 2 up, 3 down, 4 B1. Rest unknown. Test mode: compares
  $5041 with $F7 (down held).
* **tvbg_1button** IN2: 0 up, 1 down, 2 left, 3 right, 4 B1. **tvbg_2button** adds IN2 5 = B2.
  **lexiig10** adds IN2 6 = B3, 7 = B4.

### 6.4 Per-set ROM patches and descrambles

All offsets are into the ROM image as loaded.

| Init | Change | CPU view |
|---|---|---|
| init_sudelan3, init_sudelan, init_pvwwcas | three NOPs each, over the jump to itself a wrong answer from the lock chip leads to | Not done here: the chip answers (5.4). |
| init_tvbg (all tvbg sets) | **Every ROM byte** has its bits permuted (a data-line swap). MAME is unsure whether it is inside the chip or on the board. | Decoded byte bit 7 = raw bit 6, bit 6 = raw 5, bit 5 = raw 7, bit 4 = raw 0, bit 3 = raw 2, bit 2 = raw 3, bit 1 = raw 1, bit 0 = raw 4. Do it once at load; ROM bytes are only read in decoded form. |

buzztime machine_start: copies the 2 MB cartridge (or, with no cart, the 2 MB bios) over the
ROM region. It is a load-time choice, not a patch.

---------------------------------------------------------------------------------------------

## 7. Where MAME guesses, hacks or is unsure

CPU and system

1. S forced to $1FF before reset (code starts with S = $FC). A workaround for rad_tetr. MAME
   notes no known 6502 does this.
2. The custom-interrupt design is MAME's invention: NMI plus a vector override at $FFFA. Its
   comment admits it may really be a modified 6502 core. The IRQ-vector override exists but is
   unused, so BRK falls back to the normal ROM vector. Nothing is pending or acknowledged:
   masked events are lost.
3. The custom-NMI flag is never cleared, so once one has fired $FFFA/$FFFB always give the last
   level's slot.
4. The periodic timer is a pure guess: fixed 2048 Hz (first tick at 1/4096 s), no register.
   Its level 0 vs level 1 is chosen per machine config ("alt timer": all EU3A13, buzztime),
   explicitly "hack, until timer enables are understood". EU3A14 bb3 configs switch it off
   because of early unmasking. MAME's comment wants a global enable or timer-enable register.
5. $5003 and $5009 are random. $5003 might be a frame counter. $5009 is polled by rad_hnt3 and
   treated as an acknowledge by rad_bb3. Writes to $500B are unknown. $5006's masking by
   rad_bb3 is unexplained.
6. Bank latching on low-register writes (EU3A13 yes, EU3A05 no) is a guess.
7. DMA is instant, never busy, and the trigger read returns 0. On EU3A14 only the value $08
   triggers. On EP3A19A the registers write back advanced pointers and a zero length; EU3A05
   and EU3A14 leave them unchanged (one of the two models is probably wrong for the others).
8. GPIO direction registers are ignored. $5046 indexes past MAME's array. $5048-$504A are
   unknown writes. EU3A14 notes $5047/$5048 as "unknown instead of 48/49/4a".
9. EP3A19A: the NMI vector is hard-wired to $FFD4, mapped over ROM, and that breaks the ROM
   checksum. The clock /8 is "very unlikely". lexiig10 runs at 26.6 MHz just to avoid a crash.
   Its sys block may have more registers than MAME maps.
10. Clocks: EU3A05/EU3A13 use the PAL crystal for NTSC too, and the /8 divider is empirical.
    EU3A14 has no separate PAL clock. No bus wait states or DMA stalls are modelled, though
    MAME suspects the real speed depends on them.

EU3A05-family video

11. vidctrl bit meanings are inferred from observed values. Bit 7 means entry size only on
    EU3A13. Bits 4-2 are unknown.
12. Tilemap and sprite RAM addresses are fixed constants per chip ("could be fixed addresses").
13. Tile priority: high pass = priority $F only, "likely wrong". unk2 == $07 forces attr 0
    (title-screen hack).
14. Split X scroll: "can probably be configured in more ways", "exact enable conditions
    unclear". With splits at 0, every line uses X scroll C. EP3A19A forces X scroll A
    everywhere ("could be EP3A19A specific").
15. 8x8 4bpp tiles are not handled (wrong address maths).
16. Sprites: flip Y is a guess. Y == $FF is skipped (hack). Colour bit 7 forces colour 0 (hack
    for a menu). Sprite pages on EU3A13 only (rad_sinv disagrees, carlecfg needs them). Y
    wrapping is probably wrong (hardware clips at the top). Byte 7 and the rest of byte 6 are
    unknown.
17. No sprite flicker or per-line sprite limit is modelled. Real airblsjs flickers heavily.
18. Registers $5020-$5026, $5028 and $5037 are stored with no known effect.

EU3A14 video

19. Sprite-list address default per set ($14/$04/$0C) for games that never write $5150. A
    comment in the source names $5153 as the sprite RAM address register, but the code uses
    $5150, so the comment contradicts the code.
20. Tile RAM base per set ($0000 or $0800). No register is known.
21. Row-scroll enable "$5117 == $01" is a GUESS (MAME's capitals). Lines past split 4 get
    X scroll 0.
22. RAM tile layer: enable bit "questionable", gfx base hard-coded at CPU $2000, map at
    tilerambase+$700, and a **hack** that moves the map to $3980 when $5145 == $06. Drawn only
    in layout mode 3, no scroll.
23. Window/highlight registers $5100-$5106 are not emulated. $5107-$5109 have unknown meaning
    (maybe layer disables).
24. 4-byte tile entries "not yet correct". Layout mode 2 is unknown. bpp 1/3/5/6/7 not drawn for
    tiles, and 1/3/5/6 not drawn for sprites. Background tile flips are not supported. 8bpp
    tiles assumed to have only 2 palettes ("only top bit valid ... ?").
25. Sprite position offsets (-width/2-2, -height/2) were fitted by eye. 8bpp sprites OR the
    palette into the pixel without masking. 2bpp tile transparency tests the wrong bits.
26. The "adc" trackball interrupts (levels 12/13 on lines 20/40) stand in for real pulses that
    should depend on trackball speed.

Sound

27. The header says the format is not OKI or IMA ADPCM, yet the device decodes OKI ADPCM.
    Unconfirmed.
28. No rate register (fixed 8 kHz, one nibble per sample), no stop register. $50A4 unknown.
    $50A9 as interrupt mask is "maybe". The sound-end interrupts are disconnected on EU3A05 and
    EP3A19A (they made a select sound loop in rad_tetr) and connected on EU3A14.
29. The mixer has a per-channel DC offset and mangles negative samples at volume 1-2 (4.4).
30. A second "unknown" sound register pair (read returns 0; written with per-channel bits, as
    if interrupt related) exists in the device but is mapped nowhere.

Per set

31. ROM patches in sudelan3, sudelan and pvwwcas skip the lock chip's check (5.4).
32. tsbuzz-family motion inputs and buzztime port A return random data in MAME (5.4). rad_tetr player 2 is
    not emulated. bratzra's dump may be missing the game code. airblsjs is BAD_DUMP.
33. MAME lists these as behaviours of the real hardware, not emulation bugs: rad_sinv's UFO
    wraps at the screen edges; enemies in one game draw over the score panel; one score-table
    sprite is corrupt. airblsjs has heavy slowdown, sprites that wrap on X, and sound that
    sometimes stops.

---------------------------------------------------------------------------------------------

## 8. Where arqPLUG departs from MAME

* 8x8 4bpp tiles on the EU3A05's chip use the natural layout (4 bytes a tile across, 1024 bytes
  a sheet row of tiles) rather than MAME's formula, which repeats even tiles. No set uses the
  mode yet.
* EU3A14 2bpp tiles are clear pixel by pixel where the pixel is 0, not by the byte's top bits.
* EU3A14 tile layers wrap for any scroll value, where MAME's four copies leave gaps outside one
  period.
* EU3A14 8bpp sprite pens are kept inside the 512-colour palette.
* The mixed sound goes through a high-pass about 6 Hz, as through a coupling capacitor: the
  decoded ADPCM wanders far off zero on some sets (one 3-in-1 board game set averages about
  -8700). The decode itself is MAME's OKI model, which MAME's own header doubts, so the sound
  wants listening to.
* Noise inputs (the quiz handsets' port, the motion sets' sensor bit) come from a seeded
  xorshift, so a run repeats.
