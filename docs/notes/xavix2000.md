# SSD Company XaviX 2000 and XaviX 2002 / SuperXaviX

Notes from reading MAME 0.289's XaviX 2000/2002 CPU core and drivers, in our own words. They add
to `xavix.md` (the original SSD 97 / SSD 98 chip) and cover only what differs. Everything that
note says about the low bus, banking rules, interrupts, timers, DMA, sound, the math unit, tile
layers, sprites and the original I/O ports still holds unless this note says otherwise. Nothing
here is MAME's code or its names. No datasheet has turned up, so none of it is checked against
hardware. Anything MAME itself flags as a guess, unknown, TODO or a hack is marked
**(uncertain)**.

Die markings MAME lists:

- **XaviX 2000**: SSD 2000 NEC 85605-621. Adds opcodes; MAME says the die looks like the 2002's
  but shows no extra hardware. MAME's driver header says it has no bitmap modes and no 16-bit ROM
  support.
- **XaviX 2002 / SuperXaviX**: SSD 2002 NEC 85054-611. The 2000's opcodes plus video and I/O
  additions. MAME's header lists 16-bit (x16) ROMs, high-resolution bitmap modes, interlaced
  screen modes and extra I/O. Interlace isn't emulated at all.
- A later "SSD 2003 SuperXaviX" marking is known from an undumped cartridge.
- The 32-bit "XaviX II" is a different CPU in a different driver and isn't covered here.

MAME can only tell a 2000 board from an original one when the program uses the new opcodes or
the die has been looked at. Some boards in the original driver may really be 2000 chips; three
run at 2× there.

---

## 1. The XaviX 2000 CPU

### Overview

- The same 6502 core as the original XaviX: 24-bit addressing through the code bank (`0x00fe`)
  and data bank (`0x00ff`), CALLF `22` and RETF `80`, interrupt vectors in registers, NMOS ALU
  behaviour.
- **Every NMOS undocumented opcode is gone.** Each of those slots is either a new opcode or a
  1-byte NOP (table below). The 151 documented NMOS opcodes are unchanged, with the same bytes,
  flags and cycle counts as on the original chip.
- **New registers:**
  - J, K, L and M: four 8-bit registers.
  - PA and PB: two 24-bit pointer registers, each set and read one byte at a time.
  - MAME doesn't reset any of them, so their power-on value is unknown **(uncertain)**. Start
    them at 0.
- **The far-call bank byte goes on the normal stack** at `0x0100`–`0x01ff`, not on the hidden
  stack MAME uses for the original chip. Exact layouts are below.
- Clock: the 2000 boards run the CPU at 21.477272 MHz, the same as the original chip.

### How MAME counts cycles

One cycle for each bus access the opcode makes, plus one for the fetch of the next opcode, which
ends every instruction. Implied opcodes make a dummy read of the byte after the opcode, as a
stock 6502 does. Register-only work costs nothing extra. The cycle counts below come from that
rule; a few are surely not what the chip does (see the notes for each opcode).

### Opcode map: every slot that differs from a stock NMOS 6502

The new opcodes sit in a regular grid:

- Columns `x3`, `x7`, `xB` and `xF`, even rows: the eight ALU operations (ORA, AND, EOR, ADC,
  STA, LDA, CMP, SBC, in the usual 6502 row order) applied to J, K, L and M. "STA J" copies A
  into J.
- Columns `x3` and `x7`, odd rows: the same eight operations, with the memory operand read or
  written through PA (`x3`) or PB (`x7`).
- Columns `xB` and `xF`, odd rows: byte moves between A and PA (`xB`) or PB (`xF`), plus
  increment and decrement of the pointer.

| Slot | Stock NMOS | XaviX 2000 | Bytes | Cycles (MAME) |
| --- | --- | --- | --- | --- |
| `02` | KIL | CMC | 1 | 2 |
| `03` | SLO (zp,X) | ORA J | 1 | 2 |
| `04` | NOP zp | ASR zp | 2 | 4 |
| `07` | SLO zp | ORA K | 1 | 2 |
| `0B` | ANC #imm | ORA L | 1 | 2 |
| `0C` | NOP abs | ASR abs | 3 | 6 |
| `0F` | SLO abs | ORA M | 1 | 2 |
| `12` | KIL | PHX | 1 | 3 |
| `13` | SLO (zp),Y | ORA (PA) | 1 | 3 |
| `14` | NOP zp,X | ASR zp,X | 2 | 6 |
| `17` | SLO zp,X | ORA (PB) | 1 | 3 |
| `1A` | NOP | ASR A | 1 | 1 **(uncertain)** |
| `1B` | SLO abs,Y | STA PA0 (A → PA bits 7-0) | 1 | 2 |
| `1C` | NOP abs,X | ASR abs,X | 3 | 7 |
| `1F` | SLO abs,X | STA PB0 | 1 | 2 |
| `22` | KIL | CALLF (also on the original chip) | 4 | 8 |
| `23` | RLA (zp,X) | AND J | 1 | 2 |
| `27` | RLA zp | AND K | 1 | 2 |
| `2B` | ANC #imm | AND L | 1 | 2 |
| `2F` | RLA abs | AND M | 1 | 2 |
| `32` | KIL | PLX | 1 | 4 |
| `33` | RLA (zp),Y | AND (PA) | 1 | 3 |
| `34` | NOP zp,X | BIT zp,X: **not implemented in MAME** | 2? | ? **(uncertain)** |
| `37` | RLA zp,X | AND (PB) | 1 | 3 |
| `3A` | NOP | BIT #imm | 2 | 2 |
| `3B` | RLA abs,Y | LDA PA0 (A ← PA bits 7-0) | 1 | 2 |
| `3C` | NOP abs,X | BIT abs,X | 3 | 4 |
| `3F` | RLA abs,X | LDA PB0 | 1 | 2 |
| `42` | KIL | NOP | 1 | 2 |
| `43` | SRE (zp,X) | EOR J | 1 | 2 |
| `44` | NOP zp | NOP | **1** | 2 |
| `47` | SRE zp | EOR K | 1 | 2 |
| `4B` | ASR/ALR #imm | EOR L | 1 | 2 |
| `4F` | SRE abs | EOR M | 1 | 2 |
| `52` | KIL | PHY | 1 | 3 |
| `53` | SRE (zp),Y | EOR (PA) | 1 | 3 |
| `54` | NOP zp,X | NOP | **1** | 2 |
| `57` | SRE zp,X | EOR (PB) | 1 | 3 |
| `5B` | SRE abs,Y | STA PA1 (A → PA bits 15-8) | 1 | 2 |
| `5C` | NOP abs,X | JMP far `bb:hhll` | 4 | 4 |
| `5F` | SRE abs,X | STA PB1 | 1 | 2 |
| `62` | KIL | NOP | 1 | 2 |
| `63` | RRA (zp,X) | ADC J | 1 | 2 |
| `64` | NOP zp | NOP | **1** | 2 |
| `67` | RRA zp | ADC K | 1 | 2 |
| `6B` | ARR #imm | ADC L | 1 | 2 |
| `6F` | RRA abs | ADC M | 1 | 2 |
| `72` | KIL | PLY | 1 | 4 |
| `73` | RRA (zp),Y | ADC (PA) | 1 | 2 |
| `74` | NOP zp,X | NOP | **1** | 2 |
| `77` | RRA zp,X | ADC (PB) | 1 | 2 |
| `7B` | RRA abs,Y | LDA PA1 | 1 | 2 |
| `7C` | NOP abs,X | JMPF (abs): far jump through a 3-byte pointer | 3 | 6 |
| `7F` | RRA abs,X | LDA PB1 | 1 | 2 |
| `80` | NOP #imm | RETF (also on the original chip) | 1 | 7 |
| `82` | NOP #imm | STZ zp | 2 | 3 |
| `83` | SAX (zp,X) | STA J (J ← A) | 1 | 2 |
| `87` | SAX zp | STA K | 1 | 2 |
| `89` | NOP #imm | SEV | **1** | 2 |
| `8B` | ANE #imm | STA L | 1 | 2 |
| `8F` | SAX abs | STA M | 1 | 2 |
| `92` | KIL | STZ abs | 3 | 4 |
| `93` | SHA (zp),Y | STA (PA) | 1 | 2 |
| `97` | SAX zp,Y | STA (PB) | 1 | 2 |
| `9B` | SHS abs,Y | STA PA2 (A → PA bits 23-16) | 1 | 2 |
| `9C` | SHY abs,X | STY abs,X | 3 | 4 |
| `9E` | SHX abs,Y | STX abs,Y | 3 | 4 |
| `9F` | SHA abs,Y | STA PB2 | 1 | 2 |
| `A3` | LAX (zp,X) | LDA J (A ← J) | 1 | 2 |
| `A7` | LAX zp | LDA K | 1 | 2 |
| `AB` | LXA #imm | LDA L | 1 | 2 |
| `AF` | LAX abs | LDA M | 1 | 2 |
| `B2` | KIL | CLR A | 1 | 2 |
| `B3` | LAX (zp),Y | LDA (PA) | 1 | 2 |
| `B7` | LAX zp,Y | LDA (PB) | 1 | 2 |
| `BB` | LAS abs,Y | LDA PA2 | 1 | 2 |
| `BF` | LAX abs,Y | LDA PB2 | 1 | 2 |
| `C2` | NOP #imm | DEC A | 1 | 2 |
| `C3` | DCP (zp,X) | CMP J | 1 | 2 |
| `C7` | DCP zp | CMP K | 1 | 2 |
| `CB` | SBX #imm | CMP L | 1 | 2 |
| `CF` | DCP abs | CMP M | 1 | 2 |
| `D2` | KIL | NOT A | 1 | 2 |
| `D3` | DCP (zp),Y | CMP (PA) | 1 | 2 |
| `D4` | NOP zp,X | NOP | **1** | 2 |
| `D7` | DCP zp,X | CMP (PB): **not implemented in MAME** | 1 | ? **(uncertain)** |
| `DB` | DCP abs,Y | DEC PA | 1 | 2 |
| `DC` | NOP abs,X | NOP | **1** | 2 |
| `DF` | DCP abs,X | DEC PB | 1 | 2 |
| `E2` | NOP #imm | INC A | 1 | 2 |
| `E3` | ISB (zp,X) | SBC J | 1 | 2 |
| `E7` | ISB zp | SBC K | 1 | 2 |
| `EB` | SBC #imm (duplicate) | SBC L | 1 | 2 |
| `EF` | ISB abs | SBC M | 1 | 2 |
| `F2` | KIL | NEG A | 1 | 2 |
| `F3` | ISB (zp),Y | SBC (PA) | 1 | 2 |
| `F4` | NOP zp,X | NOP | **1** | 2 |
| `F7` | ISB zp,X | SBC (PB) | 1 | 2 |
| `FB` | ISB abs,Y | INC PA | 1 | 2 |
| `FC` | NOP abs,X | NOP | **1** | 2 |
| `FF` | ISB abs,X | INC PB | 1 | 2 |

The stock 1-byte NOPs at `5A`, `7A`, `DA` and `FA` are unchanged (2 cycles).

**Bold byte counts** mark slots where MAME's 2000 decodes fewer bytes than a stock NMOS 6502:

- `44`, `54`, `64`, `74`, `D4`, `F4`, `DC` and `FC` become 1-byte NOPs where the stock chip
  skips one or two operand bytes.
- `89` (SEV) and `80` (RETF) take no operand where the stock NOP #imm takes one.

Nothing shows that the NOP slots really are 1-byte NOPs. MAME may simply not know what they do
**(uncertain)**. A program that runs into one is probably already going wrong.

### Exact behaviour of each new opcode

Flags not listed are unchanged.

**Push and pull**

| Opcode | Effect | Flags |
| --- | --- | --- |
| PHX `12` | Write X at `0x0100 + S`, then S −= 1 | — |
| PHY `52` | Write Y at `0x0100 + S`, then S −= 1 | — |
| PLX `32` | Dummy stack read, S += 1, X ← byte at `0x0100 + S` | N, Z from X |
| PLY `72` | As PLX, into Y | N, Z from Y |

These behave exactly like PHA/PLA, including the stack always being on the low bus at
`0x0100`–`0x01ff`. Each pushes a single byte, so there is no byte-order question.

**Accumulator operations**

| Opcode | Effect | Flags |
| --- | --- | --- |
| CLR A `B2` | A ← 0 | Z = 1, N = 0 |
| DEC A `C2` | A ← A − 1 (8-bit wrap) | N, Z |
| INC A `E2` | A ← A + 1 | N, Z |
| NOT A `D2` | A ← A XOR `0xff` | N, Z |
| NEG A `F2` | A ← (0 − A) & `0xff` | N, Z. C and V unchanged. |
| ASR A `1A` | Arithmetic shift right: C ← bit 0; A ← (A >> 1) with bit 7 kept | C; Z; N = bit 7 |
| CMC `02` | C ← NOT C | C |
| SEV `89` | V ← 1 | V |

- ASR A is the only implied opcode MAME runs without the dummy read, so it counts 1 cycle. It is
  probably 2 on the chip **(uncertain)**.

**J, K, L, M**

| Opcodes | Effect | Flags |
| --- | --- | --- |
| ORA / AND / EOR r (`03 07 0B 0F`, `23 27 2B 2F`, `43 47 4B 4F`) | A ← A op r | N, Z |
| ADC r (`63 67 6B 6F`) | A ← A + r + C, exactly as ADC #imm, **including NMOS decimal mode when D is set** | N, V, Z, C |
| SBC r (`E3 E7 EB EF`) | A ← A − r − (1 − C), exactly as SBC #imm, including decimal mode | N, V, Z, C |
| CMP r (`C3 C7 CB CF`) | Compare A with r, as CMP #imm | N, Z, C |
| STA r (`83 87 8B 8F`) | r ← A | — |
| LDA r (`A3 A7 AB AF`) | A ← r | N, Z |

Here r is J, K, L or M for the `x3`, `x7`, `xB` and `xF` columns. There is no way to move X or Y
to or from these registers except through A.

**PA and PB, the 24-bit pointers**

| Opcodes | Effect | Flags |
| --- | --- | --- |
| STA PA0 / PA1 / PA2 (`1B`, `5B`, `9B`); PB: `1F`, `5F`, `9F` | Replace one byte of the pointer with A: 0 = bits 7-0, 1 = bits 15-8, 2 = bits 23-16. The other two bytes are kept. | — |
| LDA PA0 / PA1 / PA2 (`3B`, `7B`, `BB`); PB: `3F`, `7F`, `BF` | A ← that byte of the pointer | N, Z |
| INC PA `FB`, INC PB `FF` | Add 1 to **the low byte only**. `0xff` wraps to `0x00` with no carry into bits 8-23. | N, Z from the new low byte |
| DEC PA `DB`, DEC PB `DF` | Subtract 1 from the low byte only, wrapping `0x00` to `0xff` with no borrow | N, Z from the new low byte |
| ORA / AND / EOR (PA) `13 33 53`; (PB) `17 37 57` | A ← A op [pointer] | N, Z |
| ADC (PA) `73`, (PB) `77` | ADC with [pointer], decimal mode honoured | N, V, Z, C |
| SBC (PA) `F3`, (PB) `F7` | SBC with [pointer], decimal mode honoured | N, V, Z, C |
| CMP (PA) `D3` | Compare A with [pointer] | N, Z, C |
| CMP (PB) `D7` | MAME stops with an "unhandled opcode" error. Presumably the same as `D3` with PB **(uncertain)**. | |
| STA (PA) `93`, (PB) `97` | [pointer] ← A | — |
| LDA (PA) `B3`, (PB) `B7` | A ← [pointer] | N, Z |

- **Storage.** Each pointer is three bytes. Nothing ever carries between them: the only way to
  change bits 8-23 is a byte store from A.
- **Increment wraps within a 256-byte page.** MAME's comment says start-up code needs Z set when
  the low byte reaches `0x00`, which is why the flags come from the low byte. Treat the no-carry
  rule as MAME's reading of program behaviour **(uncertain)**. Software has to step the middle
  byte itself.
- **How [pointer] reaches memory.** Through the CPU's data path, but with the **pointer's own
  bits 23-16 used in place of the data bank**. The data-bank register is neither used nor changed.
  The code bank and the video read rules play no part. With bank = PA bits 23-16 and address =
  bits 15-0:
  - bank below `0x80` and address below `0x8000`: the low bus. Addresses `0x00fe` and `0x00ff`
    reach the code-bank and data-bank registers, so a store through a pointer can change either
    bank.
  - bank below `0x80` and address `0x8000` or above: the external bus at
    `(bank << 16) | address`.
  - bank `0x80` or above: the external bus at `((bank << 16) | address) & 0x7fffff`, for every
    address.
  - Writes to ROM are ignored. A cartridge or a board with external RAM takes them.
- MAME's own comments on these opcodes wonder whether they are really "(PA),Y". Its code adds
  nothing: no Y index **(uncertain)**.
- Cycle counts in MAME:
  - ORA, AND and EOR through a pointer make the implied dummy read, so they take 3 cycles.
  - ADC, STA, LDA, CMP and SBC don't, so they take 2.
  - The real figures are surely the same for all of them; 3 is the more plausible
    **(uncertain)**.

**Stores and BIT**

| Opcode | Effect | Flags | Bus pattern in MAME |
| --- | --- | --- | --- |
| STZ zp `82 zz` | Write `0x00` to zero page `zz` | — | The zero-page path, so `zz` = `0xfe` / `0xff` writes 0 to the code bank / data bank |
| STZ abs `92 ll hh` | Write `0x00` to `hhll` | — | Data-bank rules |
| STY abs,X `9C ll hh` | Write Y to `(hhll + X) & 0xffff` | — | Data-bank rules. No dummy read, so 4 cycles (a stock STA abs,X takes 5). |
| STX abs,Y `9E ll hh` | Write X to `(hhll + Y) & 0xffff` | — | Same, 4 cycles |
| BIT #imm `3A nn` | Test `nn` | Z = ((A & nn) == 0); N = `nn` bit 7; V = `nn` bit 6 | — |
| BIT abs,X `3C ll hh` | Test the byte at `(hhll + X) & 0xffff` | As BIT abs | Data-bank rules. Always 4 cycles, with no page-cross penalty. |
| BIT zp,X `34 zz` | MAME stops with an "unhandled opcode" error. Presumably BIT on zero page `(zz + X) & 0xff`, through the zero-page path, 4 cycles. | | **(uncertain)** |

- BIT #imm sets N and V from the operand, as BIT abs does. That differs from the 65C02's
  BIT #imm, which changes only Z.
- Indexed addresses wrap at 64 KB and stay in the current data bank; there is no carry into the
  bank.

**ASR on memory**

All forms: C ← bit 0, result = (value >> 1) with bit 7 kept, Z from the result, N = bit 7.

| Opcode | Bus pattern (MAME) | Cycles |
| --- | --- | --- |
| ASR zp `04 zz` | Operand, zero-page read, zero-page write, next opcode | 4 |
| ASR zp,X `14 zz` | Operand, operand again (dummy), read at `(zz + X) & 0xff`, dummy read of the next zero-page byte, write | 6 |
| ASR abs `0C ll hh` | Two operands, read, write of the old value, write of the new value (NMOS read-modify-write) | 6 |
| ASR abs,X `1C ll hh` | Two operands, dummy read with the unfixed high byte, read, dummy read, one write | 7 |

- **MAME's ASR zp updates the flags but writes the original value back unchanged.** It throws
  the shifted result away, and its own comment asks whether it should write back or go to A.
  The other three forms do write the shifted value. Implement ASR zp as a normal shift of the
  memory byte, and note that MAME differs **(uncertain)**.
- Zero-page forms use the zero-page path (`0xfe` / `0xff` reach the bank registers). Absolute
  forms use data-bank rules.

**Far jumps and calls**

| Opcode | Bytes | Effect | Cycles |
| --- | --- | --- | --- |
| JMP far `5C bb ll hh` | 4 | PC ← `hhll`, code bank ← `bb`. The bank byte comes first, as in CALLF. No stack access. | 4 |
| JMPF (abs) `7C ll hh` | 3 | Read a 3-byte pointer at `hhll`: PC low from `hhll`, PC high from `hh:(ll + 1)` (stays within the page, the NMOS JMP (ind) bug), new code bank from `(hhll + 2) & 0xffff` (a plain 16-bit add, which **does** cross the page). Then jump. | 6 |
| CALLF `22 bb ll hh` | 4 | See below | 8 |
| RETF `80` | 1 | See below | 7 |

- JMPF reads its pointer through the data path with **data-bank rules**, like JMP (ind) on the
  original chip. So the pointer is in RAM or registers when the data bank is below `0x80` and
  `hhll` is below `0x8000`, and in ROM otherwise.
- Pointer layout in memory: low byte, high byte, bank.
- The two page rules for JMPF (wrap for byte 1, carry for byte 2) are how MAME does it. Nobody
  has checked them **(uncertain)**. Keep pointers away from page ends.

### Stack frames on the 2000 / 2002

Pushes write at `0x0100 + S` and then decrement S. Pulls increment S and then read.

**CALLF `22 bb ll hh`**, bus order in MAME:

1. Dummy stack read.
2. **Push the current code bank.**
3. Read `bb`, then `ll`.
4. Push PCH, then PCL. PC now points at the `hh` byte, the last byte of the instruction, as JSR
   does.
5. Read `hh`. PC ← `hhll`, code bank ← `bb`.

That makes 8 cycles in MAME's count. `xavix.md` gives 9 for the original chip; by MAME's
one-cycle-per-access rule it is 8 on both chips, and the commented-out extra dummy read isn't
counted **(uncertain)**.

The frame CALLF leaves, from high to low address:

| Address | Byte |
| --- | --- |
| `0x0100 + S + 3` | Old code bank |
| `0x0100 + S + 2` | Return PCH |
| `0x0100 + S + 1` | Return PCL (points at the CALLF's last byte) |

**RETF `80`**:

1. Dummy read.
2. Dummy stack read.
3. Pull PCL, then PCH, then the code bank.
4. A dummy read at PC, then PC += 1.

That makes 7 cycles. The new code bank takes effect for the next opcode fetch. RTS on a CALLF
frame leaves the bank byte on the stack; RETF on a JSR frame pulls one byte too many. Programs
must pair them.

**BRK, IRQ and NMI**, the entry order:

1. Dummy read (BRK also skips its padding byte, as on a stock 6502).
2. Push the code bank.
3. **Force the code bank to 0.**
4. Push PCH, PCL, then P (B clear for hardware interrupts).
5. Fetch the vector, as on the original chip: from `0x7ffa`/`0x7ffb` or `0x7ffe`/`0x7fff` when
   the vector registers are enabled, otherwise from bank 0 `0xfffa` / `0xfffe`.
6. Set I.

The frame, from high to low address:

| Address | Byte |
| --- | --- |
| `0x0100 + S + 4` | Old code bank |
| `0x0100 + S + 3` | PCH |
| `0x0100 + S + 2` | PCL |
| `0x0100 + S + 1` | P |

**RTI** pulls P, PCL, PCH and then the code bank: 7 cycles.

- Cycles: BRK and interrupts take 8 with the vector from ROM, or 6 with the vector registers
  (no vector bus reads), as on the original chip.
- The data bank is never pushed or changed by any of this.
- MAME notes that some programs suggest BRK doesn't always push the bank **(uncertain)**.
- MAME moved the bank byte onto the normal stack for these chips because a SuperXaviX program
  edits its stack frames directly and expects the bank there.

### Decimal mode, reset and interrupts

- **Decimal mode:** ADC/SBC with J/K/L/M or through PA/PB use the same NMOS BCD routine as the
  stock opcodes. Nothing in the 2000 core changes decimal behaviour. CMP never uses BCD.
- **Reset:** the code bank and data bank go to 0 and the stock NMOS reset sequence runs, reading
  ROM `0x00fffc`/`0x00fffd`. J/K/L/M/PA/PB aren't touched **(uncertain)**. No other reset or
  interrupt difference from the original chip.
- **NMI during BRK:** the stock NMOS case is kept. If NMI is pending when BRK reaches its vector
  fetch, the NMI vector is taken.

---

## 2. The XaviX 2002 CPU

- **No opcodes beyond the 2000.** In MAME the 2002 device is the 2000 device under another name:
  the same opcode table, registers and stack model.
- **Clock: 2 × 21.477272 = 42.954544 MHz.** MAME sets it per machine; nothing in the CPU
  changes. MAME's own header says the chip was advertised as a "16-bit 65816 at 43 MHz", but no
  65816 opcodes are emulated or needed.
- What the doubled clock changes in MAME:
  - **The timer prescaler runs from the CPU clock,** so every timer rate doubles on 2002 boards.
    MAME's comment asks whether it should stay at 21.477 MHz **(uncertain)**.
  - **Sound stays at 21.477272 MHz** (mixer 167,791 Hz), the same as the original.
  - Frame timing in CPU cycles doubles: about 715,909 cycles per 60 Hz frame.

---

## 3. XaviX 2000 boards

- **Memory map:** identical to the original chip. They use the original low-bus map: no bitmap
  layer, no extended segments, no extra ports, no palette ports. MAME allocates 512 palette
  entries for them, but nothing reaches the upper 256 (a leftover of the 2002 setup).
- **External bus:** the original choices: the plain full 8 MB window, or 2 MB / 4 MB mirrored.
  One cartridge console maps the cartridge over the whole 8 MB (section 5).
- **I/O:** the original two ports, ADC, analog ports, timer and I/O events. No extra devices
  beyond those listed per board in section 5.
- **Inputs MAME can't explain:**
  - Several camera / motion boards read port 1 bits 1 and 2 as random values: MAME's stand-in
    for an unemulated sensor link **(uncertain)**.
  - One card-scanner console has port-1 reads answered by program counter to get through boot.
    That is a hack, not hardware.
- **Timer comments:** three 2000 sets' comments say they need a timer IRQ hack to boot, or stall
  unless the timers are disabled. The hack itself is no longer in the code. Their timer or
  nested-interrupt behaviour is likely still wrong **(uncertain)**.

---

## 4. SuperXaviX (2002) additions

### Memory-map additions (low bus)

| Address | What |
| --- | --- |
| `0x6a40`–`0x6a7f` | Extended segment registers: 16 × 32-bit |
| `0x6c00`–`0x6cff` | Bitmap palette, low byte of each entry (hue and saturation) |
| `0x6d00`–`0x6dff` | Bitmap palette, high byte of each entry (lightness and extension bits) |
| `0x6f60` | Plotter flush / mode (write) |
| `0x6f62` | Plotter data (write) |
| `0x6f63` | Plotter data (read). MAME returns random values. |
| `0x6f64`–`0x6f67` | Plotter bit address, 32-bit (read/write) |
| `0x6f78`–`0x6f7b` | Character palette port: index, hue, saturation, lightness |
| `0x6f7c`–`0x6f7f` | Bitmap palette port: index, hue, saturation, lightness |
| `0x6f80`–`0x6f99` | CRTC-like registers, block 1 (26 bytes) |
| `0x6fa0`–`0x6fa7` | CRTC-like registers, block 2 (8 bytes) |
| `0x6fb0`–`0x6fc7` | Bitmap layer parameters (24 bytes) |
| `0x7909`, `0x790b`, `0x790d` | Extended external-bus registers (write only) |
| `0x7a10`–`0x7a12` | Extra I/O ports 0-2: direction |
| `0x7a20`–`0x7a22` | Extra I/O ports 0-2: output latch |
| `0x7a30`–`0x7a32` | Extra I/O ports 0-2: input (read only) |
| `0x7ffd` | Watchdog: writes ignored |

Everything else on the low bus is as on the original chip.

### Extended segment registers `0x6a40`–`0x6a7f`

- Sixteen 32-bit **byte** addresses, little-endian. Segment *s* = bytes `0x6a40 + 4s` (bits 7-0)
  to `0x6a43 + 4s` (bits 31-24).
- Unlike the original segments (24-bit, 256-byte granularity), these give a full byte address
  that can go past 24 bits: bit 24 reaches the extra ROM region (below).
- Plain read/write storage. Reset value: not set by MAME (0).
- **Only segment 0 is used in MAME**, in two places:
  1. Tile mode `0x0d` (below).
  2. Sprite modes `0x00`, `0x01` and `0x05` on every SuperXaviX board. The sprite data address
     becomes ext-segment 0 + ordinary segment 0 + tile × w × h × bpp / 8. MAME added this for a
     board that runs sprite mode 1 but needs the extended base. Its comment doubts that this is
     the real rule; some other mode value probably enables it **(uncertain)**.
- What segments 1-15 are for is unknown in MAME. They add to the ordinary segments of the same number: two boards'
  layers in mode `0x02` take their tiles from segment 1, whose ordinary register is 0 and whose extended one has the
  address. We add the pair in every mode but `0x0d` and `0x0e` (one board's mode `0x0e` layer
  has its address in the ordinary register while the extended one still holds another screen's), and only the low 25 bits of the extended one: a program can
  leave others set above them.

### Extra ROM region above 24 bits

- Video and bitmap pixel fetches on SuperXaviX can form addresses wider than 24 bits:
  - extended segments are 32-bit;
  - the bitmap base is `start × 0x800`, up to 27 bits;
  - sprite mode 7 multiplies a 24-bit value by 8.
- **Address bit 24 set**, on a board that has a second ROM: read the second ROM at
  `address & 0x7fffff`. Otherwise read normally, through the video read rules on the low 24 bits.
- **The drawing board** has its ROM's upper half (file `0x400000`–`0x7fffff`, which its RAM hides in the
  24-bit map) at pixel addresses `0x1800000`–`0x1bfffff`. Its title and notices are there, as tiles in mode `0x07`.
- **Address bit 25 set:** MAME clears bits 25 and up, then XORs the address with `0x600000`
  before the bit-24 test. A fitness-mat board needs this for its title scroller. It is a
  pattern-fit hack; MAME guesses that ROM beyond 24 bits may appear in a shuffled order
  **(uncertain)**.
- This applies only to **pixel data** fetches: tile pixels, sprite pixels, and the bitmap layer
  when the board has a second ROM. Tile-map (tile number) fetches and the CPU never see it. The
  CPU has no way to reach the second ROM in MAME **(uncertain)**. A real board probably selects
  it with the extended bus registers or the second chip's /OE.
- Boards with a second ROM:
  - two-chip fitness and kids' cartridges: two 8 MB x16 chips, with an inverter making
    complementary /OE signals;
  - one golf cartridge whose single 8 MB chip MAME splits: the first 4 MB as normal ROM, the
    upper 4 MB as the extra region.
  - A dance-mat board's second 8 MB chip is loaded but not hooked up.

### Extended external-bus registers `0x7909`, `0x790b`, `0x790d`

Write-only in MAME. It stores them, logs them, clears them on reset and does nothing else. The
name suggests banking for the external bus, perhaps the second ROM chip **(uncertain)**. The
original `0x7900`–`0x7902` bus-control registers are still there.

### Watchdog `0x7ffd`

Writes are ignored ("looks like a watchdog"). Reads are unmapped (open bus). No reset is ever
triggered.

### Double horizontal resolution

- **Screen:** 512 × 256 total, visible 512 × 224 (lines 16-239). 60 Hz on every 2002 board in
  MAME, including the PAL-region fitness sets.
- **Tile layers, sprites and the arena keep their 256-pixel coordinates.** Each computed X column
  is doubled, and every tile or sprite pixel is drawn twice, into columns 2x and 2x + 1, with the
  priority buffer written for both. So in MAME tiles and sprites show no extra detail: they are
  the 256-wide picture stretched. Scroll X, sprite X, the X high bit, the 384 wrap and tile-row
  wrapping all work in 256-pixel units, as on the original.
- **The arena clip edges are scaled by 2** (visible from 2 × (end − 2) to 2 × (start − 3)).
- **Only the bitmap layer uses true 512-wide pixels** (high-res mode), or 256-wide doubled
  (low-res mode).
- **The raster IRQ X register is not scaled.** On the 512-wide line it fires at half the relative
  position it would have on the original. MAME may be wrong here **(uncertain)**.
- How the CRTC registers really set the width, and whether some modes are 256 wide, is unknown.
  MAME doubles unconditionally on every 2002 board **(uncertain)**.

- **Tiles and sprites reach the 512 dots too, which MAME doesn't have.** Nothing is flipped on this chip: with the
  "vertical flip" bit of a sprite or tile layer set, each pixel is one dot instead of two, the left or (with the
  "horizontal flip" bit) the right one of its pair. Programs lay two such sprites over each other for twice the detail.
  Drawn as flips, their text stands on its head, which is why MAME turns flipping off for some boards.

### Bitmap layer `0x6fb0`–`0x6fc7`

All 24 bytes are plain read/write storage. MAME reads them when it draws; it notes that a
mid-screen change would need a partial redraw. Offsets are from `0x6fb0`; 16-bit values are
little-endian.

| Offset | Name (ours) | Use in MAME |
| --- | --- | --- |
| `0x00`–`0x01` | Top | First screen line (plus a fixed 6). The 50 Hz units set it 28 further down for the same place (39 for 11), which MAME misses. |
| `0x02`–`0x03` | Bottom | Last screen line (plus 6) |
| `0x04`–`0x05` | Left | First X, before the offset below |
| `0x06`–`0x07` | Right | End X, before the offset below |
| `0x08`–`0x09` | Top address | Added to the base as (value × 8) bytes |
| `0x0a`–`0x0b` | Bottom address | Stored, not used. Probably a read cut-off **(uncertain)**. |
| `0x0c`–`0x0d` | Left address | Stored, not used **(uncertain)** |
| `0x0e`–`0x0f` | Right address | Stored, not used **(uncertain)** |
| `0x10`–`0x11` | Start | Base address = start × `0x800` (2 KB units; bit 13 of start reaches bit 24) |
| `0x12` | Step | Line pitch = step × 8 bytes (step × 64 bits) |
| `0x13` | Size | Bits 6-4 = 7 selects low-res in MAME. The other bits, perhaps scaling, aren't used **(uncertain)**. |
| `0x14` | Mode | Bit 0 enable; bits 3-1 = bpp − 1 (1-8 bpp); bits 7-4 priority |
| `0x15`–`0x17` | — | Unused |

How MAME draws it (marked "incomplete" in its own source):

- Drawn first, right after the arena fill and before tile layer 1, so its priority competes with
  the layers in the usual "at least the buffer value" way.
- For screen line y, with T = top + 6 and B = bottom + 6: drawn only when line = y − T is above 0
  (line 0 itself is skipped) and y < B. The +6 vertical offset is MAME's fit **(uncertain)**.
- Line data starts at the byte address `start × 0x800 + topaddr × 8 + line × step × 8`. Pixels
  are packed LSB first, `bpp` bits each, with no per-line padding beyond the pitch (the same
  bitstream format as tiles).
- X runs from (left − H) to (right − H) − 1, one pixel per step:
  - High-res: H = `0x90`; each pixel goes to column X of the 512-wide line.
  - Low-res: H = `0x46`; each pixel goes to columns 2X and 2X + 1.
  - Both H values are tuned per program, and one is known to be slightly off **(uncertain)**.
    MAME suspects the CRTC registers really set the position.
- **In arqPLUG** the size field (bits 6-4) is the pixel's width less one, in quarter dots of the 512-wide line: 3 is one
  dot, 7 two, and the baseball cartridge's 4 one and a quarter. Left and right count pixels of that width from a point
  `0x240` quarter dots before the picture (`0x230` at 7), which is where both of MAME's values come from.
- Colour: the pixel value indexes the 256-entry **bitmap palette** directly, with no palette
  bank. Transparent when that entry's hue field is 24-31, the same rule as the main palette.
- Memory: with a second ROM the fetch uses the extra-region rules above. Otherwise it uses the
  normal video read rules. On boards with external RAM, the fetch goes through the external-bus
  map (section 5), so the bitmap can sit in that RAM.

### Bitmap palette `0x6c00`–`0x6dff`

- 256 entries in the same 16-bit format as the main palette: entry *n* = `0x6cnn` (low) |
  `0x6dnn << 8` (high). The field layout, extension bits, colour conversion and transparency rule
  all match the main palette (`xavix.md` section 4).
- Plain RAM; writes update the colour at once.

### Palette ports `0x6f78`–`0x6f7f`

Two identical sets: `0x6f78`–`0x6f7b` for the main (character) palette and `0x6f7c`–`0x6f7f`
for the bitmap palette.

| Port | Read | Write |
| --- | --- | --- |
| +0 index | The index | Selects the entry. **No auto-increment** on any access. |
| +1 hue | 6-bit hue in bits 7-2 (bits 1-0 = 0) | Bits 7-2 become the 6-bit hue |
| +2 saturation | 4-bit saturation in bits 7-4 (bits 3-0 = 0) | Bits 7-4 become the 4-bit saturation |
| +3 lightness | 6-bit lightness in bits 7-2 | Bits 7-2 become the 6-bit lightness |

The wide fields map onto the 16-bit entry as follows; the low bit of each wide field is the
entry's extension bit:

| Wide field | Bits 5-1 (or 3-1) | Bit 0 |
| --- | --- | --- |
| Hue (6) | entry bits 4-0 | entry bit 13 |
| Saturation (4) | entry bits 7-5 | entry bit 14 |
| Lightness (6) | entry bits 12-8 | entry bit 15 |

- A port write changes only its own field (both parts) and leaves the rest of the entry.
- The colour conversion still drops the extension bit.
- The index registers aren't reset in MAME's machine reset; they start at 0.

### Bitmap plotter `0x6f60`–`0x6f67`

A bit-level writer into **external-bus memory** (in practice the external RAM on the PC-style
boards).

| Address | Read | Write |
| --- | --- | --- |
| `0x6f64`–`0x6f67` | The bytes as written | Bit address, 32-bit little-endian. **Writing `0x6f67` latches** all four bytes as the current bit address. |
| `0x6f60` | — | Flush and mode: if a partly filled byte is pending, write it to memory. Then the mode = the written value. |
| `0x6f62` | — | Plot (mode + 1) bits, taken from the written value LSB first |
| `0x6f63` | Random in MAME (unknown) **(uncertain)** | — |

Plotting each bit:

1. If no byte is pending, read the byte at external-bus address `(bitaddr >> 3) & 0x7fffff` and
   hold it.
2. Replace bit (bitaddr & 7) of the held byte with the data bit.
3. bitaddr += 1. When the new bitaddr is a multiple of 8, write the held byte back to
   `((bitaddr − 1) >> 3) & 0x7fffff` and drop it.

- So with mode = bpp − 1, one data write plots one pixel of bpp bits into a bitstream in the same
  LSB-first format the bitmap layer reads.
- Programs write `0x6f60` both before and after each run.
- Whether the bit address auto-wraps per line, or what the other mode bits mean, is unknown
  **(uncertain)**.

### CRTC-like registers `0x6f80`–`0x6f99` and `0x6fa0`–`0x6fa7`

Plain read/write storage, logged, used by nothing. Probably screen timing, position and
width/interlace control **(uncertain)**. Keep them readable.

### Tile mode `0x0d`

- In bits it is: bit 0 set, bit 1 clear, bit 2 set, bit 3 set (attribute byte), bit 4 clear.
  MAME tests for exactly `0x0d` (reg 7 bits 6-0).
- **Tile number:** 16-bit, from reg 0's page (low byte) and reg 1's page (high byte), as in mode
  `0x01`.
- **Attribute byte:** bit 3 is set, so a byte from reg 2's page at the same index replaces the
  palette (high nibble) and priority (low nibble), as in mode `0x09`.
- **Address:** tile-based from **extended** segment 0: ext-segment 0 + tile × (w × h / 8) × bpp.
  The address can be wider than 24 bits, so the extra ROM region applies.
- Tile 0 is still skipped. Everything else (scroll, flips, size) is the same as the other modes.
- MAME marks it "SuperXaviX only?" **(uncertain)**.

### Sprite modes `0x05` and `0x07`

| Mode | Tile number | Address |
| --- | --- | --- |
| `0x05` | Low + middle bytes (16-bit) | Same as mode `0x01`: segment 0 + (on SuperXaviX) ext-segment 0 + tile × w × h × bpp / 8. MAME doesn't know how it differs from `0x01` **(uncertain)**. |
| `0x07` | Low + middle + high bytes (24-bit) | value × 8, with **no segment**. Up to 27 bits, so the extra ROM region applies. Seen on one fitness-mat board **(uncertain)**. |

- Sprite mode bit 7 is ignored, as on the original.
- MAME reads the high byte for mode `0x15` too but has no case for it: it falls back to "the
  24-bit value is the address" and shows a warning **(uncertain)**.

### Flips on SuperXaviX (uncertain)

- MAME turns off sprite X and Y flips for most of the two-chip fitness and music cartridges
  (9 sets).
- It turns off tile-layer reg 3 flips for one travel-board game.
- In both cases the programs set flip bits and expect no flip. Original-chip programs in sprite
  mode 4 do expect flips. MAME can't tell whether SuperXaviX flips are broken, depend on a mode,
  or whether an opcode bug sets the bits.
- Don't copy these per-board switches. Look for a mode-based rule.

### Extra I/O ports `0x7a10`–`0x7a32`

Three 8-bit ports (0, 1, 2) with **separate addresses for direction, output and input**:

| Address | Read | Write |
| --- | --- | --- |
| `0x7a10 + n` | Direction (1 = output) | Direction. Also re-drives the output pins from the latch. |
| `0x7a20 + n` | Output latch as written | Output latch, driven on pins whose direction bit is 1 |
| `0x7a30 + n` | Pins: external input where direction = 0, latch where direction = 1 | Ignored |

- All six registers are 0 after reset.
- Unconnected inputs read `0xff` before masking.
- The board sees each output change as (latch, direction mask). MAME's own comment says it may
  have misunderstood how these ports work **(uncertain)**.

Board wiring (MAME):

| Board type | Wiring |
| --- | --- |
| Default SuperXaviX | Inputs from three button groups. Outputs ignored. |
| Two-chip fitness / music cartridges, and the boxing cartridges | **I2C EEPROM on extra port 1:** SDA = bit 3, SCL = bit 4. An output pin drives the line; an input pin releases SDA high and lets SCL fall low. SDA reads back on port 1 bit 3 when that bit is an input. Ports 0 and 2 read 0. |
| Fitness-camera board 2 | Extra port 1: SDA bit 7, SCL bit 6, open-drain (high unless driven low). SDA reads back on bit 7. MAME says this hookup doesn't work and may really be the RTC **(uncertain)**. |
| Mat dance board | Ports 0-2 read the mat buttons. |
| Step board with a 24C16 and a clock chip | Port 0 bits 0-3 are its four keys in a row, high when pressed: back, left, right and confirm in menus. |
| Fitness and dance mats with a 24C64 and a clock chip, and one step game with a camera | A 40-bit register on port 2: bit 4 low starts it over, bit 3 falling moves on, bit 5 is its data. The first six bits are the pads, low when stood on: the front row's enter, back, then the two behind (next, previous), and the row's middle two (previous, next). Bits 8-11 are the number of a step board plugged in, 2 (the program inverts what it reads, so only bit 10 is low), and 12-19 its pads: the front row's four from the left, then two contacts each for the left and right pads behind. Menus use the mat, exercises the board; without the board they wait for the player to get into position for ever. Other numbers make the program look for up to two boards on a serial line, which is not modelled. |
| The console's own cartridges (18 sets) | The same register's first six bits are the console's buttons, low when held: enter, back, down, up, left, right. MAME has none of them. Three games and their second releases (five sets) read it on port 0 of the ordinary ports instead: bit 1 low starts it over, bit 2 falling moves on, bit 0 is the data. Five of the later ones look for a step sensor numbered 1 in bits 8-11, with four pads in bits 12-15. The rackets, bats, reels and gloves are radio or camera devices, not modelled. |
| PC-style boards | Inputs read 0 (the piano board needs 0 to get past loading). Port 2 bit 2 (when an output) selects a ROM bank (section 5). |
| Several camera boards | One input bit on port 1 or 2 is random: an unemulated sensor **(uncertain)**. |

### Main port 1 EEPROM on SuperXaviX

On the SuperXaviX I2C boards that use the original port 1 (SDA bit 3, SCL bit 4), MAME drives
both lines open-drain: a pin is high unless it is an output driving 0. On original-chip boards
SCL goes low when its pin is an input. SDA reads back on port 1 bit 3.

---

## 5. Machine configurations

### XaviX 2000 (18 sets, 3 marked working)

All run the CPU at 21.477272 MHz, use the original low-bus map, NTSC 60 Hz, sound at
21.477 MHz.

| Config | External bus | Save | Extra | Sets |
| --- | --- | --- | --- | --- |
| Plain, 4 MB | 4 MB mirrored | — | — | 2 |
| 4 MB + NV RAM | 4 MB mirrored | NV RAM (top 4 KB of RAM, default `0xff`) | — | 1 |
| 4 MB + NV RAM, two sticks | 4 MB mirrored | NV RAM | Analog ports 0-3 = two 2-axis sticks, each read as (value XOR `0x7f`) + 1 | 1 |
| 24C02 | Full 8 MB window | 24C02 on port 1 (SDA bit 3, SCL bit 4) | — | 3 |
| 24C04 | Full 8 MB | 24C04, same pins | — | 3 |
| 24C04, 2 MB | 2 MB mirrored | 24C04 | — | 1 |
| 24C04, 4 MB | 4 MB mirrored | 24C04 | — | 3 |
| 24C08 | Full 8 MB | 24C08 | — | 1 |
| 24C08, 4 MB | 4 MB mirrored | 24C08 | — | 2 |
| Card-scanner cartridge console | The cartridge covers all of `0x000000`–`0x7fffff` (internal 2 MB ROM mirrored 4× when no cartridge); RAM at `0x408000`–`0x40ffff` | 24C04 on port 1 bits 3/4 | Cartridge slot; port-1 reads answered by PC (hack) | 1 |

Port wiring notes:

- Most EEPROM boards with camera or motion controllers read port 1 bits 1-2 as random.
- One ROM-only board does the same without an EEPROM.

### XaviX 2002 / SuperXaviX (50 sets, 1 marked working)

All run the CPU at 42.954544 MHz with sound at 21.477 MHz. All use the SuperXaviX low-bus map,
a 512 × 256 screen (512 × 224 visible) at 60 Hz, the extra I/O device and a 512-entry palette
(main + bitmap). The default external bus is the full 8 MB window.

| Config | External bus | Save | Extra | Sets |
| --- | --- | --- | --- | --- |
| Plain | Full 8 MB | — | Extra ports read the button groups | 2 (one has a second ROM that MAME doesn't hook up) |
| Plain, 4 MB | 4 MB mirrored | — | Tile flips forced off for this board | 1 |
| 24C02 | Full 8 MB | 24C02 on port 1 bits 3/4 (open-drain) | Some read a random camera bit | 3 |
| 24C02, 4 MB | 4 MB mirrored | 24C02 | Random camera bit on extra port 1 | 1 |
| 24C04 | Full 8 MB | 24C04 | Camera boards: random bits on port 1 bits 1-2 or the extra ports | 10 |
| 24C04, 4 MB | 4 MB mirrored | 24C04 | — | 3 |
| 24C08 | Full 8 MB | 24C08 | One golf cartridge splits its ROM into normal + extra region; one kids' mat board has a second ROM | 8 |
| 24C16 | Full 8 MB | 24C16 | — | 1 |
| Boxing cartridge (camera) | Full 8 MB | 24C08 on **extra port 1** bits 3/4 | Random bits on main port 1 bits 1-2 | 2 |
| Two-chip fitness / music / kids' cartridges | Full 8 MB + 8 MB extra region | 24C64 on extra port 1 bits 3/4 | Sprite flips forced off on 9 of them; 4 are PAL-region units (`0x6ff9` reads PAL) still run at 60 Hz; some carry an RTC (not emulated) | 11 |
| Mat dance board | 4 MB mirrored | 24C02 on port 1 | Extra ports 0-2 = mat buttons | 1 |
| Fitness-camera board 2 | Full 8 MB | 24C16 on extra port 1 bits 7/6 (doesn't work in MAME) | RTC on board (not emulated) | 1 |
| PC-style console (keyboard + mouse) | See below | — (24C64 on the board, not hooked up) | Cartridge slot; mouse on analog ports 0-1 | 4 |
| PC-style console with piano | Full 8 MB | — (24C64, not hooked up) | Mouse on analog ports 0-1; extra ports read 0 | 1 |
| Drawing toy | See below | — | — | 1 |

Count check: 2 + 1 + 3 + 1 + 10 + 3 + 8 + 1 + 2 + 11 + 1 + 1 + 4 + 1 + 1 = 50.

**PC-style console external bus:**

| Range | What |
| --- | --- |
| `0x000000`–`0x7fffff` | Internal 8 MB ROM. MAME loads it with its 2 MB quarters swapped in pairs: file quarter 0 at `0x200000`, 1 at `0x000000`, 2 at `0x600000`, 3 at `0x400000`. That looks like an inverted address line A21 ("inverted line?" in MAME). |
| `0x500000`–`0x5fffff` | **Banked ROM window.** Extra port 2 bit 2 = 0 shows ROM `0x500000`; 1 shows ROM `0x700000`. Two variants need it for loading-screen and desktop bitmaps. |
| `0x600000`–`0x67ffff` | **512 KB RAM** (the bitmap buffer). The plotter and the bitmap layer use it. |

- A cartridge (up to 4 MB, power of two) is copied, mirrored, over ROM `0x000000`–`0x3fffff`.
- These boards and the piano and drawing boards turn off MAME's ROM fast path. **Opcode fetches
  and tile-map / bitmap reads go through the external-bus map**, so code and bitmaps can sit in
  external RAM. An emulator should always route code and video reads through the board's
  external-bus map; the fast path is only a MAME speed trick.

**Drawing toy external bus:**

| Range | What |
| --- | --- |
| `0x000000`–`0x7fffff` | ROM |
| `0x400000`–`0x4fffff` | 1 MB RAM |
| `0x600000`–`0x6fffff` | 1 MB RAM |

A second 2 MB ROM is dumped but not mapped ("banked or extended video bus?") **(uncertain)**.

Found from its program, and how arqPLUG has it:

- That second ROM is flash at `0xc00000`–`0xdfffff`, which the plotter writes. `0xe00000` up is the low half's mirror again:
  the program fades its palette through the RAM at `0xe1fc00`.
- Eight buttons, high when pressed: extra port 0 bits 4, 6 and 7 and extra port 1 bits 0 to 4.
- The pen is a mouse on `0x7b10` and `0x7b11`, cleared by writing 0. A pixel is 16 steps, and the second axis counts upwards.

**In arqPLUG:** every reader, the bitmap layer included, goes through the board's external bus,
so it sees the external RAM and the ROM window. MAME's bitmap fetch still reads ROM directly even
on these boards; the pictures come out the same. The mouse axes rest at `(0 ^ 0x7f) + 1 = 0x80`
on the PC-style and hockey boards and `0x7f` on the resort board, from MAME's port read
handlers. The PC-style desktops alternate between two pictures from frame to frame, so a check
against MAME's run can land one frame out of phase. Frame N - 1 of ours then matches MAME's
frame N, as with 1799 against 1800, to within the mouse pointer.

**Hardware MAME lists but doesn't emulate:**

- the 32 × 32 IR camera sensors on the bowling and boxing cartridges;
- an nRF24E1 radio daughterboard on a fishing cartridge (its 8051 firmware is dumped);
- S-35390A RTCs on most two-chip cartridges;
- a dsPIC and op-amps on a dance board.

---

## 6. Known gaps and MAME uncertainties

1. **Unimplemented opcodes.** BIT zp,X (`34`) and CMP (PB) (`D7`) stop MAME with an error. Their
   meaning and timing are inferred from the grid.
2. **ASR zp (`04`) in MAME discards its result** and writes back the old byte. MAME's own TODO
   asks whether it is right.
3. **Cycle counts.**
   - ASR A takes 1 cycle.
   - Pointer ALU ops are split 3/2 for no reason.
   - CALLF is 8 against the original note's 9.
   - The new NOP slots' lengths are unknown.
   - All of these are MAME's access-count artefacts, not measurements.
4. **PA/PB.**
   - Increment and decrement touch only the low byte; MAME's comment points to start-up code
     that needs Z on the low byte.
   - Whether there is a hidden Y index is unknown.
   - Reset values are unknown.
5. **JMPF (abs) page rules.** Byte 1 wraps within the page, byte 2 carries; neither is checked.
6. **Bank byte on the stack.** The 2000/2002 frame layout comes from one program that edits
   frames. MAME also notes BRK may not always push the bank.
7. **Timer clock on 2002.** It doubles with the CPU in MAME, which itself questions this. Several
   2000 boards stall with timer or nested-IRQ trouble.
8. **Bitmap layer.**
   - The screen offsets (`0x90` / `0x46` / +6) are tuned per program.
   - Line 0 is skipped.
   - The address-limit registers and the "size" register are ignored.
   - High-res vs low-res is guessed from size bits 6-4.
   - MAME calls the drawing "incomplete".
9. **Extended segments.** Only segment 0 is used. Its addition in sprite modes 0/1/5 is a guess
   from one program.
10. **Extra ROM region.**
    - Bit 24 selects the second ROM for pixel data only.
    - The bit-25 "XOR `0x600000`" rule is a hack.
    - The CPU can't reach the second ROM in MAME.
    - The extended bus registers `0x7909`/`0x790b`/`0x790d` do nothing.
11. **Double resolution.** Tiles and sprites are only pixel-doubled. The raster IRQ X isn't
    scaled. The CRTC registers do nothing. Interlace isn't emulated.
12. **Flips.** MAME switches sprite or tile flips off per board on several SuperXaviX programs.
    The real rule is unknown.
13. **Sprite modes.** How mode `0x05` differs from `0x01` is unknown. Mode `0x15` isn't handled.
    Mode `0x07` comes from one program.
14. **Extra I/O.**
    - MAME isn't sure of the port model.
    - Plotter data reads return random values.
    - Camera, radio and RTC peripherals aren't emulated.
    - One board's EEPROM hookup is known not to work.
15. **PAL.** The PAL-region SuperXaviX sets still run at 60 Hz with the NTSC clock.
16. **Working state.** Only 3 of the 18 XaviX 2000 sets and 1 of the 50 SuperXaviX sets are marked
    working. MAME's comment on one 2000 board suggests buggy 2000 opcodes as a cause, so the
    opcode table itself may still hold errors.

## Found in arqPLUG by reading the sets' own programs

- **Timer interrupt.** Writing `0x7c00` with bit 6 (interrupt enable) clear drops a pending timer
  interrupt, as writing bit 7 does. Two fitness cartridges' handlers stop the timer by writing 0 and
  return; with the interrupt left pending they never leave the handler.
- **Clock chip.** A Seiko S-35390A on extra port 1, SDA on bit 7 and SCL on bit 6: the fitness-camera
  board 2 and the two-chip fitness cartridges. Device bytes `0x60`-`0x6f`, each a register, every byte
  least significant bit first. It starts at 1 January 2007 with its power-lost flag set, so a program
  asks for the date as it would with a flat battery, and it runs on emulated time.
- **Fitness-camera board 2's EEPROM** is a 24C16 on main port 1, bits 3 and 4. Bits 7 and 6 of extra
  port 1, where MAME has it, are the clock's.
- **Fitness-camera board 1's EEPROM** is on extra port 1, bits 3 and 4, not main port 1.
- **The drawing board's flash** is 16 Mbit at `0xc00000`-`0xdfffff` of the external bus, for the CPU's
  banks, DMA and the plotter alike. The plotter writes it as 16-bit words, low byte first, with AMD's
  commands at words `0x555` and `0x2aa`, and `0x6f63` reads the byte at the plotter's address and
  moves on by 8 bits. The program polls bit 7 there. Its drawings are kept in the last sectors.

## The console's motion controllers

A receiver puts what it hears on port 1 bit 0. The line rests high; its fall raises I/O event 0, and the program turns
the event off and times the bits with the timer. All of this comes from the cartridges' own receiving code and from
trying each code. The bit lengths are what each program waits between two looks at the line, in 21.477 MHz cycles.

| Controller | Bit | Frame |
| --- | --- | --- |
| Rackets | 7434 | Start (low), six bits high first, stop (high). 16 of the 64 values are valid. They stand for `0x10`-`0x17` (forehand) and `0xe0`-`0xe7` (backhand): bit 0 is the player, bits 1-2 the speed, and speed 0 on the `0xe0` side is the racket's button, which tosses the ball. The program wants a code twice before it takes it. |
| Bat | 5650 | Start, a 0, then seven bits and seven bits, low first. With bits 0-2 of the first and 3-5 of the second changed over, one is the other's complement. The value's bits 0-1 are the swing's speed and bits 2-5 four buttons. |
| Ball | 5650 | Start, a 1, then seven bits: `0x43`, `0x4a`, `0x51` or `0x58`. `0x4a` is a pitch. |
| Golf sensor | 8455 | Two groups of ten bits, each with a low start bit, a one being a low line: where the club head is, six bits each way. The data come in pairs, one bit of each number; the pair in the middle is followed by a bit set when both are 0. Each group's parity is odd without those bits. The second group's last three bits are the sensor's four keys. A swing is the last positions it saw: past the ball in one direction for a right-hander, and the further apart they are the harder. |

In arqPLUG X and Y are the usual swings (forehand and backhand, full and soft bat, full and soft club), L is the racket's
button and the hard club, and R makes a racket's swing hard, throws the ball and swings a left-hander's club. How long a
swing keeps sending, and the club's path across the sensor, are ours.

## The camera

Some twenty games watch a sticker, a glove or a ball that throws back the light of the unit's own lamp. The camera gives
32 by 32 dots through the converter's channel 0. Its lines are on port 1 (port `0x7a01`) or, on the later boards, on
extra port 1 (`0x7a31`):

| Bit | Direction | What it does |
| --- | --- | --- |
| 1 | in | Low between pictures, high while one is sent. Its fall raises I/O event 1, which two of the later programs start from. |
| 2 | in | The dots' clock. It rests high between pictures; every line is 33 falls, and the programs pass over the first. |
| 5 | out | The lamp, lit when high. |

- The programs take one picture without the lamp and one with it and subtract, so only what the lamp lights is left.
- They tell the pause from a dot by reading bit 2 high four or five times running, 33 cycles from first to last at
  the least, so a dot's high part is shorter than that. The pause is longer than 9344 cycles: two programs time their
  capture that long after event 1.
- The earlier programs start a conversion when bit 2 falls and read it at once. The later ones read the last
  conversion at the rise and start the next.
- What counts as an object is 8 or more over the dark picture (14 on one). The size of it is the player's distance:
  one program asks for the player to step back from anything over about nine dots.
- The dots' rate is ours; a picture has to be shorter than 255 of the timer's 512-cycle steps.

The hands are ours too. The stick shows one hand and moves it. X, Y, L and R swing it across, down, back and up, or in
the two-handed games swing the right and left hands inwards and up. A button kept down holds its hand still before the camera.

### udance's foot sensors

The program clocks 40 bits in on extra port 0: it drops pin 6 once, then raises and drops it for each bit and reads
pin 4. A reading is 1, 0, 1, six numbers of six bits (lowest first) and a 1; anything else is thrown away. The
numbers are the first foot's distance from the right edge, its distance from the near edge and whether it is down (0
is not), then the second foot's. The program tells left from right by which foot was nearer last time, so it wants to
see both standing first, and it takes a step only from a foot that was up and comes down.

## Buttons nobody lists

MAME gives many sets' ports as unnamed switches. Those boards' buttons are port 0's low pins in order, high when pressed
(extra port 0's on the later boards): confirm, back, previous, next. The karaoke consoles' are a grid instead. Port 0
puts out a line, and port 1's bits 0 and 1 read back echo and effects (line 0), key down and up, backing down and up,
tempo down and up, and select and cancel (line 4). The music console's grid has lines 1 to 4 and reads back on port 0's
own low four bits. The drum console's two pads are on the converter's channels 0 and 1.

The music console has three more chips on port 1, which nobody has identified. What they do here is what its cartridges'
programs send and check; they start over for good if a check fails.

- Two are on an I2C bus, pin 5 the data and pin 4 the clock. The one at device byte `0xFC` has to read `0xC1` in register
  `0x0A`, its ID by the look of it. The one at `0x4A` is only written. Both are taken as 256 plain registers.
- The third shares the data pin, has its clock on pin 1 and is picked by pin 6 low. It takes words of 16 bits: a register's
  number (4), 1 to read it, and 11 of data, highest first, a bit taken as the clock rises and one given as it falls. The
  programs write 7 to register 6 and have to read it back.

The songs keep the same pace at twice the CPU's clock, so nothing says it has a faster one.

The slot machine console's start button (port 0's pin 5) and medal slot (port 1's pin 0) are high at rest and low when used,
which MAME has the other way round. Every cartridge's program turns those two over as it reads them. Most only look for a
change, but one looks at the level and took both as held down.

## The toy robot controllers

One console's controllers are toy robots, which talk to it down a serial line on port 1's pin 2. The pin rests high and its
fall is I/O event 2. A byte is a start bit, eight data bits lowest first and upside down, and a stop bit, each 80 steps of
the timer at prescaler 5 (5,120 cycles). The programs look a byte up in a table, where the ones they don't know are 0:

| Value | Sent as | What |
| --- | --- | --- |
| `10`-`17` | `03 84 87 0f 90 1e 37 af` | The switches of a robot whose head is the cartridge |
| `30`-`37` | `09 0a 95 96 18 1b 22 a5` | The switches of the first player's robot |
| `70`-`77` | `28 2b ac 2e b2 b4 39 3a` | The same for the second player's |
| `90`-`9f`, `b0`-`bf` | `40`-`4f`, `50`-`5f` | The first player's robot's number, and its complement |
| `d0`-`df`, `f0`-`ff` | `60`-`6f`, `70`-`7f` | The same for the second player's |

- The numbers are sent with even parity in bit 7. The console's own game knows 0 to 10.
- The switches are bit 0, the attack, and bits 1 and 2, the two sides.
- The program looks once a frame and drops both a number and a complement that don't match, so they have to come in the
  same frame.
- It forgets switches it hasn't heard of for three frames. Its own game takes any switches at all, even none down, for a
  press, so a robot says nothing when it's left alone.
- The second player's robot isn't connected, and neither are the two voltages the programs measure.

## More controllers, by what their programs read

### Light guns

The chip keeps the beam's place when a gun sees it: `0x6FFC`/`0x6FFD` is how far along the line, `0x6FFE`/`0x6FFF` the line,
and it raises an I/O event (0 on two units, 3 on the two hunting ones). A gun sees the beam on a dozen lines running, and the
programs average them. Two places come from the programs: in one unit's own calibration, a shot at the middle of the picture
gives 145 along and 148 down with nothing calibrated. The hunting units read 8 lines further down, by shooting at a target.
The second gun (`0x7B18`-`0x7B1B`, event 1) isn't connected.

### Swords

The rackets' signal and codes, with a high before each. Code `0x16` is a full swing one way, and `0x08` is the trigger on the
hilt, which chooses. Port 1's pin 5 is high at rest. The second sword isn't connected.

### The baton

Timer steps of 6,400 cycles, bits told by the time from one fall to the next: 2 steps a one, 4 a nought, 2 more on the first.
Ten bits, a number of five and its complement, lowest first. 1 to 12 are the movements and 13 steps the menus' cursor. In
another mode the program also talks to the baton, which isn't done.

### The pad on the arm

Steps of 2,940 cycles: a start of seven low and three high, then twelve bits of three steps, low for a one. Six are
buttons and movements, two keep the line changing and the last four are parities. The program keeps what it last heard, so
letting go has to be sent, and more than once.

### The baseball bat

Converter channels 0 and 1 are its tilt, signed, 16 directions as the program reads them. While it is swung a sensor pulses
event 0: two pulses in a frame are a soft swing, four to seven a middling one and eight a hard one. The title wants a swing.

### The television computers

A mouse on `0x7B10`/`0x7B11`, which the program reads and sets back to where it wants it, its button on port 0's pin 7; an
icon opens on two presses within 30 frames. The keyboard is eight rows at bank `0xE0`: each low address line that is high
picks one, and a held key reads as a one. Four of the five share one layout.
The fifth has no mouse. Port 0's eight pins and port 1's first pick from nine rows there, and the same address reads them.

### The mat of six panels

Extra port 0, high when stepped on: pin 0 chooses, 1 to 3 are the three symbols, 4 and 5 go right and left.
