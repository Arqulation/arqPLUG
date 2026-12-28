# XaviX 2 behaviour notes (for arqPLUG)

These notes describe what MAME 0.289 does for the XaviX 2 chip, in our own words: tables, bit layouts and
prose. They were written from reading `src/devices/cpu/xavix2/` (core and disassembler) and
`src/mame/tvgames/xavix2.cpp` (the machine). No MAME code is reproduced. Sets are named only by their MAME
short name.

MAME's driver is at an early stage. Every set is flagged not working, with imperfect graphics and sound,
and there is no sound emulation at all. Read these notes as "what MAME does today", not as a hardware
manual. Section 4 lists the parts that are guesses.

The die is marked "SSD 2002-2004 NEC 800208-51". It is an SSD Company design, but the CPU is a 32-bit
RISC-like core, not a 6502 derivative like XaviX and SuperXaviX.

---------------------------------------------------------------------------------------------------

## 1. CPU

### 1.1 Programmer-visible state

| Item | Width | Notes |
|---|---|---|
| R0-R5 | 32 | General registers. |
| R6 (SP) | 32 | General register. The SP-relative load/store forms use it as their base. |
| R7 (LR) | 32 | General register. Subroutine calls write the return address here; `jmp lr` reads it. |
| PC | 32 | Full 32-bit program counter. Instructions are 1-4 bytes long and need no alignment. |
| HR[0..63] | 32 each | "High" or system registers, reached only through two move instructions (C8-CB). The meanings MAME knows are listed below. The rest are plain storage in MAME. |
| ILR1 | 32 | Interrupt return address, saved on interrupt entry. |
| IF1 | 8 | Saved copy of the flags (low 8 bits of HR[4]), taken on interrupt entry. |
| wait latch | 1 | Set by the `wait` instruction (FE) until an interrupt arrives. |
| EI delay counter | small int | Set to 2 by `ei`. See 1.7. |

HR meanings used by the core:

| HR | Meaning |
|---|---|
| HR[0] | Multiply result, low 32 bits. |
| HR[1] | Multiply result, high 32 bits (64-bit forms only). |
| HR[2] | Division quotient. |
| HR[3] | Division remainder. |
| HR[4] | Flags register (layout below). Writing it with `hr[4] = rN` changes the flags and I directly. |

Flags (HR[4]):

| Bit | Name | Meaning |
|---|---|---|
| 0 | Z | Result was zero. |
| 1 | N | Bit 31 of the result. |
| 2 | C | Carry out of an add. **For subtract and compare it is a borrow**: set when the first operand is below the second, unsigned. |
| 3 | V | Signed overflow. |
| 4 | I | Interrupt enable (1 = enabled). |
| 5-31 | — | Not used by the core. Flag-setting operations leave them alone. `rti1` clears bits 8-31, because only 8 bits are saved. |

### 1.2 Reset and power-on

* At power-on MAME clears R0-R7, all 64 HR registers, the wait latch and the interrupt input, and sets PC to 0.
* On reset: PC = **0x40000000** (ROM offset 0) and HR[4] = 0, so all flags and I are clear. General registers
  and the other HR registers are *not* cleared on reset. ILR1, IF1 and the EI delay counter are never
  initialised; treat them as 0.
* There is a single interrupt vector at **0x40000010** (ROM offset 0x10). See 1.7.

### 1.3 Memory interface and byte order

* One 32-bit address space with a 32-bit data bus. **Data accesses are little-endian**: the byte at the
  lowest address is the least significant.
* Data sizes: byte, 16-bit word and 32-bit long. The video engine also makes 64-bit reads, which are two
  little-endian 32-bit halves with the low half at the lower address.
* Alignment: the core puts no alignment rule on addresses. Instruction fetch goes one byte at a time.
  For unaligned data accesses MAME's memory system assembles the bytes little-endian. What the hardware
  does with them is unknown, so do the same.
* Unmapped reads return 0 and unmapped writes are ignored (MAME defaults).

### 1.4 Instruction fetch, length and field extraction

The first opcode byte sets the instruction length through its **top three bits**:

| First byte | Top 3 bits | Length |
|---|---|---|
| 0x00-0x1F | 000 | 4 bytes |
| 0x20-0x5F | 001, 010 | 3 bytes |
| 0x60-0xDF | 011-110 | 2 bytes |
| 0xE0-0xFF | 111 | 1 byte |

The instruction bytes are packed into a 32-bit work value **W, most significant first**: byte 0 → W[31:24],
byte 1 → W[23:16], byte 2 → W[15:8], byte 3 → W[7:0]. Bytes past the instruction's length are zero. This
is big-endian field order even though data is little-endian. All field positions below refer to W.

Register fields:

| Field | W bits | Note |
|---|---|---|
| Ra (destination, or the value stored) | 24-22 | Bit 24 is the **low bit of the opcode byte**. That is why most operations take two opcode values, even and odd, for Ra = 0-3 and 4-7. |
| Rb (source or base) | 21-19 | |
| Rc (second source) | 18-16 | |

Immediate fields (s = sign-extended from the top bit of the field, u = zero-extended):

| Name here | W bits | Extension | Used by |
|---|---|---|---|
| A24 | 23-0 | u | absolute jump/call (08, 09) |
| H22 | 21-0 | placed at bits 31-10, low 10 bits zero | 4-byte load high (02/03) |
| K19 | 18-0 | s | 4-byte add/sub/move, memory offset |
| U19 | 18-0 | u | 4-byte AND/OR/XOR |
| D16 | 23-8 | s (16-bit) | 3-byte relative branch/call (28, 29) |
| K14 | 21-8 | s | 3-byte SP offset, absolute address |
| H14 | 21-8 | placed at bits 31-18, low 18 bits zero | 3-byte load high (22/23) |
| K11 | 18-8 | s | 3-byte add/sub/compare, base+offset |
| U11 | 18-8 | u | 3-byte AND/OR/XOR |
| D8 | 23-16 | s (8-bit) | 2-byte conditional branch (D0-DF) |
| U6 | 21-16 | u | HR index (C8-CB) |
| K6 | 21-16 | s | 2-byte add/sub/move/compare, SP offset |
| U3 | 18-16 | u | 2-byte shift amount |
| K3 | 18-16 | s | 2-byte base+offset (-4..+3) |

Some fields overlap the Rb and Rc positions. Where an instruction uses such an immediate it has no Rb or Rc.

### 1.5 Flag-setting helpers (named here for the tables)

* **ADD(a,b)**: r = a + b (mod 2^32). Z = (r == 0). N = r[31]. C = unsigned carry out of bit 31.
  V = signed overflow (a and b have the same sign and r has the other). All of Z, N, C and V are written.
* **SUB(a,b)**: r = a − b. Z and N as above. C = borrow (1 when a < b unsigned). V = signed overflow of the
  subtraction (a and b differ in sign and r's sign differs from a's).
* **LOGIC(r)**: Z and N from r. **C and V are cleared.**
* **LSL(v,s)**, with s the full 32-bit unsigned amount:
  * s = 0: result v. Z and N from v. C = V = 0.
  * 1 ≤ s ≤ 31: result v << s. Z and N from the result. C = bit (32 − s) of v, the last bit shifted out. V = 0.
  * s = 32: result 0. Z = 1. C = bit 0 of v. N = V = 0.
  * s > 32: result 0. Z = 1, all others 0.
* **LSR(v,s)**:
  * s = 0: as for LSL.
  * 1-31: result v >> s, zero-filled. Z from the result, N = 0. C = bit (s − 1) of v. V = 0.
  * s = 32: result 0. Z = 1. C = bit 31 of v.
  * s > 32: result 0. Z = 1 only.
* **ASR(v,s)**:
  * s = 0: as for LSL.
  * 1-31: arithmetic shift. Z and N from the result. C = bit (s − 1) of v. V = 0.
  * s ≥ 32: if v is negative the result is 0xFFFFFFFF with **only C set (N stays clear)**, a MAME quirk;
    otherwise the result is 0 with only Z set.
* Each helper writes only bits 0-3 of HR[4]. I and the higher bits are kept.

Register shift amounts (AA-AF) use the **whole 32-bit Rc value**, with no masking to 5 bits.
Immediate shifts (6A-6F) can only shift by 0-7.

### 1.6 Complete opcode table

"pc" is the address of the instruction itself and "next" is pc + length. All branches are **relative to
the instruction's own address**, not to the next one. There are **no delay slots**. Calls store "next" in
R7. Mnemonic spellings are ours.

#### 4-byte instructions (0x00-0x1F)

| Opcode | Mnemonic | Operation | Flags |
|---|---|---|---|
| 00/01 | add Ra, Rb, K19 | Ra = Rb + K19 | ADD |
| 02/03 | movh Ra, H22 | Ra = W[21:0] << 10 | — |
| 04/05 | sub Ra, Rb, K19 | Ra = Rb − K19 | SUB |
| 06/07 | mov Ra, K19 | Ra = K19. MAME takes 22 bits, but all twelve sets write negative numbers with bits 21-19 clear (07FFE0 for −32) | — |
| 08 | jmp A24 | PC = (pc & 0xFF000000) \| A24 | — |
| 09 | jsr A24 | R7 = next; PC = (pc & 0xFF000000) \| A24 | — |
| 0A/0B | and Ra, Rb, U19 | Ra = Rb & U19 | LOGIC |
| 0C/0D | or Ra, Rb, U19 | Ra = Rb \| U19 | LOGIC |
| 0E/0F | xor Ra, Rb, U19 | Ra = Rb ^ U19 | LOGIC |
| 10/11 | ld.bs Ra, (Rb+K19) | Ra = sign-extended byte | — |
| 12/13 | ld.bu Ra, (Rb+K19) | Ra = zero-extended byte | — |
| 14/15 | ld.ws Ra, (Rb+K19) | Ra = sign-extended 16-bit | — |
| 16/17 | ld.wu Ra, (Rb+K19) | Ra = zero-extended 16-bit | — |
| 18/19 | ld.l Ra, (Rb+K19) | Ra = 32-bit | — |
| 1A/1B | st.b (Rb+K19), Ra | store low 8 bits of Ra | — |
| 1C/1D | st.w (Rb+K19), Ra | store low 16 bits | — |
| 1E/1F | st.l (Rb+K19), Ra | store 32 bits | — |

The absolute jump and call keep the **top byte of the current PC**, so code running from ROM
(0x40xxxxxx) stays inside 0x40xxxxxx.

#### 3-byte instructions (0x20-0x5F)

| Opcode | Mnemonic | Operation | Flags |
|---|---|---|---|
| 20/21 | add Ra, Rb, K11 | Ra = Rb + K11 | ADD |
| 22/23 | movh Ra, H14 | Ra = W[21:8] << 18 | — |
| 24/25 | sub Ra, Rb, K11 | Ra = Rb − K11 | SUB |
| 26/27 | cmp Ra, K11 | compute Ra − K11 and discard it. MAME takes 14 bits; epo_ssk2 compares with 758 and then loads 7FF58 as the limit, both −168 | SUB |
| 28 | bra D16 | PC = pc + D16 | — |
| 29 | bsr D16 | R7 = next; PC = pc + D16 | — |
| 2A/2B | and Ra, Rb, U11 | | LOGIC |
| 2C/2D | or Ra, Rb, U11 | | LOGIC |
| 2E/2F | xor Ra, Rb, U11 | | LOGIC |
| 30-3F | ld/st via (SP+K14) | same eight load/store kinds and order as 10-1F; base is R6, offset K14, Ra is the data register | — |
| 40-4F | ld/st via (Rb+K11) | same eight kinds as 10-1F; offset K11 | — |
| 50-5F | ld/st absolute K14 | same eight kinds; address = K14 sign-extended to 32 bits, no base register | — |

Within each group of 16 the order is: +0/1 byte signed load, +2/3 byte unsigned load, +4/5 word signed,
+6/7 word unsigned, +8/9 long load, +A/B byte store, +C/D word store, +E/F long store.

Absolute (50-5F) addressing reaches 0x00000000-0x00001FFF (low RAM) and **0xFFFFE000-0xFFFFFFFF, all of the
I/O registers**. Expect games to use these forms for hardware access.

#### 2-byte instructions (0x60-0xDF)

| Opcode | Mnemonic | Operation | Flags |
|---|---|---|---|
| 60/61 | add Ra, K6 | Ra = Ra + K6 | ADD |
| 62/63 | mov Ra, K6 | Ra = K6 (sign-extended) | — |
| 64/65 | sub Ra, K6 | Ra = Ra − K6 | SUB |
| 66/67 | cmp Ra, K6 | Ra − K6, discarded | SUB |
| 68/69 | — | undefined (no operation in MAME) | — |
| 6A/6B | asr Ra, Rb, U3 | Ra = ASR(Rb, U3) | ASR |
| 6C/6D | lsr Ra, Rb, U3 | Ra = LSR(Rb, U3) | LSR |
| 6E/6F | lsl Ra, Rb, U3 | Ra = LSL(Rb, U3) | LSL |
| 70-7F | ld/st via (SP+K6) | eight kinds as above, base R6 | — |
| 80/81 | add Ra, Rb, Rc | Ra = Rb + Rc | ADD |
| 82/83 | adc Ra, Rb, Rc | Ra = Rb + Rc + C. MAME has nothing here; ban_dbz adds 64-bit squares with it at 04ba5c | ADD |
| 84/85 | sub Ra, Rb, Rc | Ra = Rb − Rc | SUB |
| 86/87 | sbc Ra, Rb, Rc | Ra = Rb − Rc − C. MAME has nothing here; read from the 64-bit division at ban_dbz's 016deb, where C is always clear, so the borrow is by analogy with 82 | SUB |
| 88 | jmp (Rb) | PC = Rb | — |
| 89 | — | undefined | — |
| 8A/8B | and Ra, Rb, Rc | | LOGIC |
| 8C/8D | or Ra, Rb, Rc | | LOGIC |
| 8E/8F | xor Ra, Rb, Rc | | LOGIC |
| 90-9F | ld/st via (Rb+K3) | eight kinds as above, offset −4..+3 | — |
| A0/A1 | not Ra, Rb | Ra = ~Rb | **none** |
| A2/A3 | mov Ra, Rb | Ra = Rb | none |
| A4/A5 | neg Ra, Rb | Ra = 0 − Rb | **none** |
| A6/A7 | cmp Ra, Rb | Ra − Rb, discarded | SUB |
| A8 | jsr (Rb) | R7 = next; PC = Rb | — |
| A9 | — | undefined | — |
| AA/AB | asr Ra, Rb, Rc | Ra = ASR(Rb, Rc) | ASR |
| AC/AD | lsr Ra, Rb, Rc | Ra = LSR(Rb, Rc) | LSR |
| AE/AF | lsl Ra, Rb, Rc | Ra = LSL(Rb, Rc) | LSL |
| B0/B1 | mulu Ra, Rb | HR[0] = low 32 bits of Ra × Rb | none |
| B2/B3 | muls Ra, Rb | HR[0] = low 32 bits of signed product (same bits as B0) | none |
| B4/B5 | muls64 Ra, Rb | HR[1]:HR[0] = 64-bit signed product (see note). MAME has B4 and B6 the other way round; the sets square negative distances and multiply 16.16 numbers with B4, and use B6 on bytes and words read without a sign | none |
| B6/B7 | mulu64 Ra, Rb | HR[1]:HR[0] = 64-bit unsigned product (see note) | none |
| B8-BB | — | undefined | — |
| BC/BD | divs Ra, Rb | if Rb ≠ 0: HR[2] = Ra / Rb, HR[3] = Ra mod Rb, both signed | none |
| BE/BF | divu Ra, Rb | if Rb ≠ 0: the same, unsigned | none |
| C0-C7 | — | undefined | — |
| C8/C9 | mfhr Ra, U6 | Ra = HR[U6] | none (reading HR[4] gives the flags) |
| CA/CB | mthr U6, Ra | HR[U6] = Ra | writing HR[4] replaces all flags, I included |
| CC-CF | — | undefined | — |
| D0-DF | Bcc D8 | if condition holds: PC = pc + D8 | — |

Notes on multiply and divide:

* **64-bit multiply note:** MAME forms the product at 32-bit width before widening it. As a result B4
  leaves HR[1] = 0, and B6 leaves HR[1] equal to the sign of the low 32 bits of the product. This is
  almost certainly a MAME bug. **Implement a true 64-bit product**, unsigned for B4 and signed 32×32 for
  B6, unless a game turns out to depend on the bug.
* Divide: signed division truncates toward zero and the remainder takes the sign of the dividend (the
  usual C rule). Division by zero leaves HR[2] and HR[3] **unchanged** and raises no exception.
  0x80000000 / −1 is undefined in MAME and would trap the host on x86. Give quotient 0x80000000 and
  remainder 0.
* No multiply or divide changes the flags. They are timed like any other 2-byte instruction (1.8).

Branch conditions (D0-DF). The names follow the disassembler and the conditions are what the core
tests:

| Op | Name | Taken when |
|---|---|---|
| D0 | bvs | V |
| D1 | bltu | C (borrow: unsigned less than) |
| D2 | beq | Z |
| D3 | bleu | C or Z |
| D4 | bmi | N |
| D5 | bra | always |
| D6 | blts | N ≠ V |
| D7 | bles | Z or (N ≠ V) |
| D8 | bvc | not V |
| D9 | bgeu | not C |
| DA | bne | not Z |
| DB | bgtu | not C and not Z |
| DC | bpl | not N |
| DD | bnv | never (a 2-byte no-op) |
| DE | bges | N = V |
| DF | bgts | not Z and N = V |

#### 1-byte instructions (0xE0-0xFF)

| Op | Mnemonic | Operation (core) |
|---|---|---|
| E0 | jmp lr | PC = R7 |
| E1 | rti1 | HR[4] = IF1 (zero-extended from 8 bits); PC = ILR1 |
| E2 | (rti2 in the disassembler) | no operation in the core |
| E3 | (rti3 in the disassembler) | no operation in the core, which has a comment calling it rti2 |
| E4-EF | — | undefined, no-op |
| F0 | | clear C |
| F1 | | set C |
| F2 | | clear V (not proven) |
| F3 | | set V (not proven) |
| F4 | | clear N (not proven) |
| F5 | | set N (not proven) |
| F6 | | clear Z |
| F7 | | set Z |
| F8 | di | clear I, effective at once |
| F9 | ei | set I; interrupts are held off for one more instruction (1.7) |
| FA, FB | — | undefined |
| FC | nop | |
| FD | — | undefined |
| FE | wait | halt until an interrupt (1.7) |
| FF | — | undefined |

**F0-F7 naming conflict:** the disassembler labels the even opcode of each pair "set" (stc, stz, stn, stv)
and the odd one "clear". The executing core does the reverse: even clears, odd sets. MAME runs the core's
version. Real code settles two pairs: even clears and odd sets, and **F6/F7 are Z, where MAME has V**.
ban_naru's hit test (042485, 042489) returns "inside" with F7 and "outside" with F6, and its callers skip on
`bne`; 26 calls in two sets do the same. F0/F1 are C, tested with `bgeu` and `bltu`. F2-F5 are then V and N, in an
order nothing seen proves.

Undefined opcodes: the core still fetches all their bytes (with the length from the top three bits),
charges the cycles and does nothing else. No illegal-instruction trap exists.

### 1.7 Interrupts

There is one maskable interrupt input. The external interrupt controller (2.5) drives it as a level.

**Entry.** An interrupt is taken when the input is asserted **and** (I = 1 **or** the CPU is in `wait`). Then:

1. ILR1 = PC of the next instruction to run. If the CPU was in `wait`, ILR1 = the wait instruction's
   address + 1, so the return goes past the 1-byte wait.
2. IF1 = HR[4] (low 8 bits).
3. I is cleared in HR[4]. The other flags stay as they were.
4. The wait latch and the EI delay counter are cleared.
5. PC = **0x40000010**.

There is no stack push: ILR1 and IF1 are single registers, so nested interrupts need the handler to save
them (presumably through HR moves; nothing in MAME exposes ILR1 or IF1 as HR numbers). The handler finds
the source by reading the controller's level register (0xFFFFFC00) and acknowledges it at 0xFFFFFC04.

**Return.** `rti1` (E1) restores HR[4] from IF1 and jumps to ILR1.

**`wait` (FE).** Sets the wait latch, then checks for an interrupt at once. If the input is asserted the
interrupt is taken **even when I = 0**, and it returns to the byte after the wait. Otherwise the PC stays
on the wait instruction and the CPU burns the rest of its time slice; it re-executes the wait on the next
slice. In a from-scratch core, treat this as "idle until the interrupt input is asserted, then enter the
handler regardless of I".

**`ei` delay.** `ei` sets I and loads a counter with 2. Before each later instruction the counter is
decremented, and only when it reaches 0 is the interrupt checked. In effect **one instruction after `ei`
runs before a pending interrupt can be taken**.

**When MAME checks.** MAME only checks for interrupts (a) at the start of each execution time slice, if
no EI delay is pending, (b) when the EI delay runs out, and (c) in `wait`. It does *not* check between
every instruction, so its interrupt latency is up to one scheduler slice. A real core presumably checks
every instruction. Recommendation: check before every instruction while the EI counter is 0. This
differs from MAME in one case: after `rti1` with the line still asserted, our core re-enters at once
while MAME waits for the next slice.

`di`, and writing HR[4] directly, take effect at once with no delay.

### 1.8 Timing

* Each instruction costs **one cycle per byte fetched** (1-4 cycles). MAME charges nothing extra for
  memory accesses, multiplies, divides or taken branches. The core reports a minimum of 1 and a maximum
  of 5 cycles, but nothing reaches 5.
* CPU clock: **98,000,000 Hz** (a placeholder, per the "unknown CPU" note).
* `wait` uses up the rest of the slice; in practice the CPU sleeps until the next interrupt.

---------------------------------------------------------------------------------------------------

## 2. Machine

### 2.1 Clocks and screen

| Item | Value in MAME |
|---|---|
| CPU | 98 MHz |
| Screen refresh | 60 Hz, fixed (no PAL mode) |
| Vertical blank | 2500 µs |
| Output size | 640 × 400, all visible |
| Sound | none emulated; a stereo speaker is declared. "Unknown sound hardware." |

The internal drawing canvas is **2048 × 1024** pixels (section 2.7). The visible 640 × 400 window is cut
from its centre: canvas x 704-1343 (0x2C0-0x53F), canvas y 312-711 (0x138-0x2C7). That is (1024 − 320,
512 − 200).

### 2.2 Address map

| Range | Size | What | Behaviour |
|---|---|---|---|
| 0x00000000-0x0000FFFF | 64 KiB | Work RAM | read/write |
| 0x00010000-0x00FFFFFF | ~16 MiB | ROM, low mirror | ROM byte at offset A (the address equals the offset; the first 64 KiB of ROM is hidden behind RAM). Read-only. |
| 0x40000000-0x40FFFFFF | 16 MiB | ROM | ROM offset = address − 0x40000000. Read-only. The reset and interrupt vectors are here. |
| 0xC0000000-0xC00007FF | 2 KiB | Palette | 512 entries, 32 bits each (2.6) |
| 0xC0000800-0xC001FFFF | ~126 KiB | RAM | plain read/write; its use is unknown (probably video or work RAM) |
| 0xFFFFE000-0xFFFFE013 | | DMA | 2.3 |
| 0xFFFFE200-0xFFFFE20B | | PIO (buttons, EEPROM) | 2.4 |
| 0xFFFFE238-0xFFFFE239 | | Debug serial port | 2.8 |
| 0xFFFFE400-0xFFFFE417 | | Draw-list triggers | 2.7 |
| 0xFFFFE600-0xFFFFE64B | | Video setup, CRTC | 2.7 |
| 0xFFFFFC00-0xFFFFFC0B | | Interrupt controller | 2.5 |
| anything else | | unmapped | reads 0, writes ignored |

The ROM region is always 16 MiB. An 8 MiB ROM fills the lower half and the upper half reads 0 (MAME
erases the region to 0x00 before loading).

All register addresses below are byte addresses. On the 32-bit little-endian bus a "16-bit register at
X" covers bytes X and X+1, and a "32-bit register at X" covers X-X+3. MAME's handlers mostly ignore the
byte-lane mask (DMA and PIO excepted, where partial writes merge into the register), so write them at
their natural width.

### 2.3 DMA engine

| Address | Width | R/W | Meaning |
|---|---|---|---|
| 0xFFFFE000 | 32 | W | Source address. Partial writes merge. |
| 0xFFFFE004 | 16 | W | Destination address, **16-bit**, so in practice inside work RAM 0x0000-0xFFFF |
| 0xFFFFE008 | 16 | W | Byte count |
| 0xFFFFE00C | 8 | W | Control / start |
| 0xFFFFE010 | 8 | R | Status: 6 while DMA interrupt 12 is pending, otherwise 0 |
| 0xFFFFE010 | 8 | W | Writing 2 acknowledges (clears) interrupt 12. Other values are ignored. |

Control values:

* **3** ("main"): copy *count* bytes from *source* to *destination*.
* **7** ("ROM"): the same, but the source becomes *source* OR 0x40000000, so a ROM offset can be given.
* Any other value does nothing.

Behaviour: MAME copies the whole block **at once**, at the moment of the control write, one byte at a
time with both addresses counting up. It then schedules interrupt 12 to fire after *count* CPU cycles
(count / 98 MHz seconds). A count of 0 copies nothing and raises the interrupt almost at once.
Destination + i is computed at 32 bits, so a block that runs past 0xFFFF goes on into the ROM mirror,
where the writes are ignored. The registers are not changed by a transfer.

Quirk: interrupt 12 is only latched if it is enabled (2.5). Polling the status register with interrupt
12 disabled therefore always reads 0.

Machine reset clears source, destination and count.

### 2.4 PIO: buttons and EEPROM

| Address | Width | R/W | Meaning |
|---|---|---|---|
| 0xFFFFE200 | 32 | R/W | Mode word 0: pins 0-15 |
| 0xFFFFE204 | 32 | R/W | Mode word 1: pins 16-31 |
| 0xFFFFE208 | 32 | R/W | Data |

Mode words: 2 bits per pin. Pin p (0-31) uses bits 2·(p mod 16)+1 : 2·(p mod 16) of mode word p ÷ 16.
**Field value 3 makes the pin an output.** MAME treats 0, 1 and 2 as inputs; their real meanings (pull-up,
open drain, and so on) are unknown. Mode words read back what was written. Partial writes merge.

Data register:

* Write: stores the 32-bit output latch (partial writes merge).
* Read: for each pin, an output pin gives its latch bit and an input pin gives the external input bit.
  As a formula: (inputs AND NOT outmask) OR (latch AND outmask).

After every write to a mode word or to the data register, the board logic updates the EEPROM lines from
the current outmask and latch:

| Board | SDA pin | SCL pin |
|---|---|---|
| motion boards (ban_*) | 21 | 20 |
| fitness cartridges | 16 | 17 |
| plain boards (epo_*) | — no EEPROM connected — | |

* SDA to the EEPROM = the latch bit if the SDA pin is an output, otherwise **1** (released, pulled up).
* SCL to the EEPROM = the latch bit if the SCL pin is an output, otherwise **0**. (This low-when-released
  clock is a MAME choice; the hardware probably pulls it high.)
* Reading the SDA pin as an input gives the EEPROM's SDA output. The SCL pin reads 0 as an input.

All buttons are **active high** (1 = pressed). The bit lists per board are in section 3.

### 2.5 Interrupt controller

Interrupt levels 0-12 exist. MAME keeps three masks of 32 bits, using the low 13 bits:

| Address | Width | R/W | Meaning |
|---|---|---|---|
| 0xFFFFFC00 | 8 | R | Lowest-numbered active level (0-12), or 0xFF if none |
| 0xFFFFFC04 | 16 | W | Acknowledge: each 1 bit clears that level's active bit |
| 0xFFFFFC08 | 16 | R/W | "NMI" mask (MAME's name), read back as written |
| 0xFFFFFC0A | 16 | R/W | Enable mask, read back as written |

* When a source raises level L, it becomes active only if bit L is set in the enable mask **or** the NMI
  mask. Otherwise the event is dropped (not held pending).
* The CPU's interrupt input is asserted whenever any active bit is set and released when the last one is
  cleared, whether by acknowledge, by the DMA status write, or by an enable write. The input is a level,
  and the CPU's I flag gates it (1.7).
* The "NMI" mask does **not** produce a non-maskable interrupt. Its levels go through the same CPU input
  and are still masked by I. The only difference MAME makes is that a level in this mask is latched even
  when it is not enabled.
* Writing the enable mask is meant to clear active bits for levels being disabled. MAME's version of this
  is broken (it shifts by the inverted mask value), so in practice it clears nothing useful. Do what was
  meant: active &= new_enable | nmi_mask, then update the line.
* Priority: the level register only reports the lowest active number. Software decides what to service.

Known sources:

| Level | Source |
|---|---|
| 7 | Vertical blank, once per frame at 60 Hz. MAME names it "timer" but raises it from vblank. |
| 8 | Unknown. MAME only raises it from a debug key. |
| 10 | Unknown. MAME only raises it from a debug key. |
| 12 | DMA finished (2.3) |
| others | never raised |

Reset clears the active mask. The enable and NMI masks are not reset; treat them as 0 at power-on.

### 2.6 Palette and colour

* 512 entries at 0xC0000000 + 4·n. Write each as a 32-bit word; only the low 16 bits matter.
* Written format (RGB555 plus a transparency bit):

| Bits | Field |
|---|---|
| 4-0 | Red (5 bits) |
| 9-5 | Green |
| 14-10 | Blue |
| 15 | 1 = transparent |

* Conversion to 8 bits per channel: c8 = (c5 << 3) | (c5 >> 2).
* MAME stores the converted value, not the raw word. Reads give 0xFFRRGGBB, or **0** for a transparent
  entry. Raw 15-bit values do not read back. (Whether the hardware returns the raw value is unknown. Keep
  the raw word and return it, unless a game shows otherwise.)
* The **background colour** register (0xFFFFE60E, 16-bit, write-only) uses the same RGB555 layout. Bit 15
  is ignored there: the background is always opaque.
* There is no colour index 0 rule. Only bit 15 of the palette entry decides transparency.

### 2.7 Video: draw lists into a canvas

MAME has no tilemaps and no separate sprite layers. All drawing is a **list of rectangular bitmap
objects**, painted into a 2048 × 1024 canvas of 32-bit colours. The list is drawn when software writes a
trigger register.

Registers:

| Address | Width | R/W | Meaning |
|---|---|---|---|
| 0xFFFFE400 | 16 | W | List 0 address (16-bit, so in work RAM) |
| 0xFFFFE404 | 16 | W | List 0 entry count |
| 0xFFFFE408 | 8 | W | List 0 trigger: any write draws list 0 at once |
| 0xFFFFE40C | 16 | W | List 1 address |
| 0xFFFFE410 | 16 | W | List 1 count |
| 0xFFFFE414 | 8 | W | List 1 trigger |
| 0xFFFFE600 | 16 | R/W | List 0 "B" address: stored and read back, never used |
| 0xFFFFE602 | 16 | R/W | List 0 "B" count: stored, unused |
| 0xFFFFE604 | 16 | R/W | List 1 "B" address: stored, unused |
| 0xFFFFE606 | 16 | R/W | List 1 "B" count: stored, unused |
| 0xFFFFE608 | 16 | W | Size-descriptor table address (16-bit) |
| 0xFFFFE60A | 16 | R | Always reads 0x0240 (MAME comment: "pal/ntsc") |
| 0xFFFFE60E | 16 | W | Background colour (RGB555) |
| 0xFFFFE622 | 16 | W | Data-base table address (16-bit) |
| 0xFFFFE630 | 16 | R | Always reads 0x0210 (meaning unknown) |
| 0xFFFFE632 | 16 | R | Always reads 0x0210 (meaning unknown) |
| 0xFFFFE634-0xFFFFE64B | 12 × 16 | W | CRTC registers 0-11 (register n at 0xFFFFE634 + 2n). Logged and ignored. |

Values software writes to the CRTC (two modes seen; both ignored by MAME):

| Reg | "NTSC?" (63.55 µs line) | "PAL?" (64 µs line) |
|---|---|---|
| 0 | 50034 (0xC372) | 49924 (0xC304) |
| 1 | 463 (0x1CF) | 457 (0x1C9) |
| 2 | 6760 (0x1A68) | 6758 (0x1A66) |
| 3 | 522 (0x20A) | 545 (0x221) |
| 4 | 770 (0x302) | 765 (0x2FD) |
| 5 | 525 (0x20D) | 627 (0x273) |
| 6 | 9 | 8 |
| 7 | 15 | 13 |
| 8 | 3 | 3 |
| 9 | 3 | 3 |
| 10 | 3 | 3 |
| 11 | 43 (0x2B) | 23 (0x17) |

Register 5 looks like total lines (525 against roughly 625). Our guess: registers 1-4 are horizontal and
vertical display and sync positions. Unverified.

#### Frame sequence in MAME

1. At the start of vblank MAME first **shows** the 640 × 400 centre window of the canvas.
2. Straight after that, in the same vblank event, it fills the **whole canvas** with the background
   colour and raises interrupt 7.
3. During the frame, software builds lists and writes triggers. Each trigger paints its list into the
   canvas at once, over what is already there.
4. At the next vblank the result is shown, and so on.

The picture shown is therefore everything drawn between two vblanks. With two lists, list 0 and list 1
are painted in the order their triggers are written. Nothing about one list's priority affects the other.

#### List entry format (64-bit, little-endian, 8 bytes per entry, at list_address + 8·i)

| Bits | Field |
|---|---|
| 10-0 | X position in the canvas (0-2047) |
| 20-11 | Y position (0-1023) |
| 28-21 | Depth (8 bits), used only for sorting |
| 29 | unknown (logged only) |
| 35-30 | Size-descriptor index (6 bits) |
| 39-36 | unknown |
| 41-40 | Horizontal scale factor (MAME has only seen 1 and 2) |
| 45-42 | unknown |
| 47-46 | Vertical scale factor (only 1 and 2 seen) |
| 57-48 | Data offset, in 32-byte units (10 bits) |
| 63-58 | Data-base index (6 bits) |

MAME's log labels bits 36-41 and 42-47 as two 6-bit fields ("w" and "h"). The scale factors are the top
2 bits of each, so the lower 4 bits of each may mean something.

Size descriptor: a 32-bit little-endian word at size_table + 4 × (size index):

| Bits | Field |
|---|---|
| 7-0 | Width − 1 (1-256 pixels) |
| 15-8 | Height − 1 (1-256 lines) |
| 23-16 | unknown |
| 26-24 | Bits per pixel − 1 (1-8 bpp) |
| 31-27 | Palette bank (5 bits) |

Data base: a 16-bit little-endian word at base_table + 2 × (base index).

Pixel data start address = (data base << 14) + (data offset × 32). Because the base is 16 bits, the
address lies below 0x40000000: in practice the low ROM mirror (0x00010000 and up) or work RAM.

#### Painting one list

1. For every entry i (0 to count−1) build a sort key: depth in the high part, i in the low 16 bits.
2. Sort the keys in **descending** order and paint in that order. The **highest depth is painted first**,
   so the **lowest depth ends on top**. MAME paints the higher index first at equal depth. The chip does the
   opposite: **later entries end on top**. ban_naru lists its backdrop first and its buttons after it, all at 250.
3. For each object:
   * width w, height h, bpp b and bank from its descriptor; X, Y, scales sx and sy and data address from
     the entry.
   * Clip: if X + w > 2048, w = 2048 − X; if Y + h > 1024, h = 1024 − Y. MAME clips the *unscaled* size,
     so with scale 2 it can write past the canvas. **Clip per output pixel instead.**
   * For each row: **start on a fresh 64-bit word** (read 8 bytes little-endian and step the address on
     by 8). Take pixels from the **least significant bits first**, b bits each. When fewer than b bits are
     left in the current word, throw the rest away and read the next word. A pixel never straddles two
     words, and each row starts on a new word. So a row takes ⌈w / ⌊64/b⌋⌉ words, and the rows follow
     one another directly in memory.
   * Colour = palette[(bank << b) | pixel]. If that entry is transparent (0 in MAME's stored form) the
     pixel is skipped. Otherwise it fills an sx × sy block at canvas (X + col·sx .. +sx−1,
     Y + row·sy .. +sy−1).
   * A scale field of 0 draws nothing; 3 would triple.
4. Palette index range: (bank << b) | pixel can exceed 511 when b ≥ 5 and the bank is large (up to
   31·256 + 255 at 8 bpp). MAME reads past its table there. Mask the index to 9 bits (& 0x1FF) and flag
   it in logs.

Entry and table reads use 32-bit address arithmetic from a 16-bit base, so a long list can run past
0xFFFF into the ROM mirror.

No raster or line timing is modelled. Nothing reads a beam position, and no hblank or line interrupt
exists.

### 2.8 Debug serial port

| Address | R/W | Behaviour |
|---|---|---|
| 0xFFFFE238 | W | Text output, one character per write. 0x0A ends a line (MAME logs it); 0x0D and 0x00 are ignored. |
| 0xFFFFE238 | R | Always 0 |
| 0xFFFFE239 | R | Status, always 0x02: bit 1 = ready to send, bit 0 = data received (never) |

Logging this port is useful for bring-up, since games print debug text through it.

### 2.9 EEPROM (I2C serial EEPROM)

| Board | Chip MAME fits | Size | Address bytes | Write page |
|---|---|---|---|---|
| motion (ban_*) | 24C08 | 1 KiB | one byte; address bits 9-8 go in device-select bits 2-1 | 16 bytes |
| fitness | 24C64 | 8 KiB | two bytes (high, low) | 32 bytes |

Standard 24Cxx protocol: start, device byte 1010xxx + R/W, then address byte(s), data, ack after each
byte. A page write wraps inside its page. Sequential reads run on. MAME's blank state is **all 0xFF**.
The chip MAME fits sometimes differs from the one on the board (section 3).

### 2.10 Sound

Not emulated, and MAME has no idea of the sound registers. Any write the game makes outside the
registers above falls into unmapped space. Logging unmapped writes during bring-up is the way to find
the sound hardware.

### 2.11 Machine reset summary

Reset clears the DMA source, destination and count, the active interrupt mask and the background colour,
and resets the CPU (1.2). It does **not** clear the palette, RAM, PIO modes and latch, list registers,
interrupt enable and NMI masks, or the canvas (the next vblank clears the canvas).

---------------------------------------------------------------------------------------------------

## 3. Sets

All sets: CPU at 98 MHz, the address map above, 60 Hz, 640 × 400, no sound. Each ROM is loaded at offset
0 of a 16 MiB region that is zero-filled first. Every set is flagged NOT WORKING, IMPERFECT GRAPHICS and
IMPERFECT SOUND.

Three machine variants:

| Variant | Used by | EEPROM | PIO hook | Input map |
|---|---|---|---|---|
| motion | ban_naru, ban_bldj, ban_dbz, ban_db2j | 24C08, SDA pin 21, SCL pin 20 | yes | the motion map |
| plain | epo_dabj, epo_dab2j, epo_dtcj, epo_sskj, epo_ssk2, epo_pabj | none | none | **empty**: every input pin reads 0 |
| fitness | domfitad, dombikec | 24C64, SDA pin 16, SCL pin 17 | yes | the fitness map |

### 3.1 Per-set table

| Set | Year | Maker | ROM | Size | CRC32 | SHA1 | Variant | EEPROM fitted in MAME | Board EEPROM per MAME comment |
|---|---|---|---|---|---|---|---|---|---|
| ban_naru | 2006 | Bandai / SSD | (file named after the title) | 8 MiB | e3465ad2 | 13e3d2de5d5a084635cab158f3639a1ea73265dc | motion | 24C08 | — |
| ban_bldj | 2006 | Bandai / SSD | bldj.u2 | 8 MiB | aa865fe3 | 2f5f4809a07a2f5671f81aa22e379c11c43943a0 | motion | 24C08 | 24C04 at U3 |
| ban_dbz | 2005 | Bandai / SSD | dbz.u2a | 8 MiB | 7e535ea2 | 6c746af763273bd9e47929c3ba857c7af563bf79 | motion | 24C08 | 24C02 at U3 |
| ban_db2j | 2006 | Bandai / SSD | db2j.u3 | 8 MiB | 7362ac0d | f1880470f0db56135d9bc88d7193d037ac49b996 | motion | 24C08 | AT24C08 (matches) |
| epo_dabj | 2006 | Epoch / SSD | dabj.u3 | 8 MiB | 9ebc1384 | 38abaebd05bc9ab300ee5fbf37bd88ce9cbd20e1 | plain | none | — |
| epo_dab2j | 200? | Epoch / SSD | dab2j.u4 | 8 MiB | e3d12ee6 | a2f930f4ffe778e02556b5e1a1836f88888e7c82 | plain | none | — |
| epo_dtcj | 2006 | Epoch / SSD | dtcj.u2 | 8 MiB | 64c2aabb | 14f02eb01f1c6e76202f7a70818c300ba23fd879 | plain | none | AT24C04 at U4 (not hooked up) |
| epo_sskj | 2006 | Epoch / SSD | sskj.u2 | 8 MiB | 3344b2fc | cda27bd1c7d6ccdb6da06cd837aa9cde5a58e5e4 | plain | none | AT24C04 at U4 (not hooked up) |
| epo_ssk2 | 2008 | Epoch / SSD | ssk2.u2 | 8 MiB | d5902e48 | 010bc2417814ded24a474d9165f6b9523af7d1ef | plain | none | 24CS04 (not hooked up) |
| epo_pabj | 2007 | Epoch / SSD | pabj.u3 | 8 MiB | ac46991c | 06c2b493824085502e96a7c1e46e9e89433e7301 | plain | none | — |
| domfitad | 2008 | Decathlon / SSD | (file named after the title) | 16 MiB | a7917081 | 95ae5dc6e64a78ae060cb0e61d8b0af34a93c4ce | fitness | 24C64 | "has SEEPROM and an RTC" |
| dombikec | 2008 | Decathlon / SSD | (file named after the title) | 16 MiB | 3447fce5 | c7e9e9cd789a17ac886ecf253f67753213cf8d21 | fitness | 24C64 | — |

Notes:

* The ban_* sets are Bandai motion-play units. The epo_* sets are Epoch TV-play units.
  domfitad and dombikec are cartridges for a fitness "interactive system", where the SoC sits in the
  cartridge and the base is only a TV adapter. Other cartridges for that system use the older XaviX chip.
* Match ROMs by CRC/SHA1, not by file name.
* For the plain sets the board EEPROMs (24C04-class, 512 bytes, with address bit 8 in device-select bit 1)
  are on the board but MAME doesn't wire them. Their SDA/SCL pins are unknown. A good first guess is to
  try the motion boards' pins and then the fitness ones, and watch which pins the game switches to output.
* For ban_bldj and ban_dbz MAME fits a 24C08 where the board has a 24C04 or 24C02. A 24C08 model answers
  every smaller chip's addresses, so it works unless the game probes the size by wrap-around.
* domfitad has an RTC on the board that MAME does not emulate. Nobody knows how it is connected (likely
  more PIO pins).

### 3.2 Input maps (PIO data register bits, active high)

MAME's names are generic ("button N"); the real button meanings are unknown except where noted.

**Motion map** (ban_naru, ban_bldj, ban_dbz, ban_db2j):

| Bit | Input |
|---|---|
| 0-13 | Player 1 buttons 3-16, in order (bit 0 = P1 B3 … bit 13 = P1 B16) |
| 14 | Player 2 button 1 |
| 15 | Player 2 button 2 |
| 16 | Player 1 button 1, labelled "B / Execute" |
| 17 | Player 1 button 2, labelled "D / Cancel" |
| 18 | Joystick up |
| 19 | Joystick down |
| 20 | EEPROM SCL (reads 0 as an input) |
| 21 | EEPROM SDA (reads the EEPROM's data output) |
| 22-31 | Player 2 buttons 3-12, in order (bit 22 = P2 B3 … bit 31 = P2 B12) |

**Fitness map** (domfitad, dombikec), as MAME has it; the real buttons are a register, further down:

| Bit | Input |
|---|---|
| 0-15 | Player 1 buttons 1-16, in order |
| 16 | EEPROM SDA (reads the EEPROM's data output) |
| 17 | EEPROM SCL (reads 0) |
| 18-31 | Player 2 buttons 3-16, in order (bit 18 = P2 B3 … bit 31 = P2 B16) |

**plain map** (all epo_* sets): no inputs defined. Every input pin reads 0.

These maps look like placeholders: every pin that isn't EEPROM gets a button. The real controllers are
motion or sensor devices (swing, drum, step, bike) whose interfaces are unknown, and interrupts 8 and 10
may come from them.

---------------------------------------------------------------------------------------------------

## 4. What MAME marks uncertain or unimplemented

Things MAME states outright (flags or comments):

1. **The whole system is not working.** Every set carries NOT WORKING, IMPERFECT GRAPHICS and IMPERFECT
   SOUND.
2. **The CPU is "unknown"**, so the 98 MHz clock is a guess.
3. **Sound hardware is "unknown"** and not emulated at all.
4. The read-only value at 0xFFFFE60A (0x0240) is commented only "pal/ntsc". The values at 0xFFFFE630 and
   0xFFFFE632 (0x0210) have no comment.
5. The CRTC registers are only logged. The NTSC and PAL value sets are recorded with question marks.
6. Draw-list scale fields: "only 1 and 2 seen as values so far".
7. In the draw-list entry, bit 29, bits 36-39 and bits 42-45 are logged as "?" or unnamed. So are
   bits 23-16 of the size descriptor.
8. Interrupt level 7 is named "timer" but is raised by vblank. Levels 8 and 10 are only reachable from
   debug keys, so their real sources are unknown.
9. `rti2` and `rti3` (E2, E3) are named in the disassembler but do nothing in the core.
10. Some board comments list EEPROMs that MAME doesn't fit (all the Epoch boards) or fits as a different
    size. The fitness cartridge's RTC is mentioned but not emulated.

Things the code shows are guesses or bugs, though it does not say so:

11. **F0-F7 flag operations:** the disassembler and the core give opposite set/clear meanings.
12. **64-bit multiplies** (B4-B7) lose the high word because of a 32-bit intermediate.
13. **Writing the enable mask** tries to clear disabled pending levels with a broken shift.
14. The **"NMI" mask** is not a real NMI. It only lets a level latch while disabled.
15. **Interrupts are checked only at slice boundaries** (plus after `ei` and in `wait`), not per
    instruction.
16. **Timing:** one cycle per instruction byte; memory, multiply, divide and branch costs are not
    modelled.
17. **DMA** completes instantly, with only the interrupt delayed by *count* cycles. Only control values 3
    and 7 are understood. The status value 6 and the acknowledge value 2 are observed constants.
18. **PIO mode field values** other than 3 all mean "input" with unknown pull behaviour. A released SCL
    reads low in MAME.
19. **Palette reads** return the converted colour, not the raw value.
20. **Video is a guess** at the frame level: canvas size, centre window, "clear everything to the
    background at vblank", painting at trigger time, the sort order, and the second set of list
    registers (0xFFFFE600-0xFFFFE607), which is stored but never used. Clipping ignores scaling, and
    large palette banks index past the 512-entry table.
21. **Unmapped areas:** no sound, timer, ADC/sensor, RTC or watchdog registers are mapped. Anything a game
    touches outside the map reads 0.
22. **Reset state** of HR registers other than HR[4], and of ILR1 and IF1, is undefined in MAME.
23. **Unaligned data access** follows MAME's generic behaviour, not anything known about the hardware.

### Suggested bring-up order for arqPLUG

1. Build the CPU from section 1 with a trace mode that prints the HR moves and the debug-port text (2.8).
2. Boot ban_naru (it has the most wiring in MAME) and log every unmapped access, so the sound and other
   blocks show up.
3. Implement the draw lists (2.7) with per-pixel clipping and masked palette indices. Compare frames with
   MAME's, keeping in mind that MAME's output is itself imperfect.
4. Settle F0-F7 by finding a flag-op sequence in ROM code followed by a conditional branch whose intent
   is clear (for example a flag op used to force a following conditional branch either way).

---------------------------------------------------------------------------------------------------

## 5. In arqPLUG

Where the core departs from MAME, and what running it showed:

* The 64-bit multiplies give the full product, and turning a level off in the enable mask drops it if
  pending (what MAME's broken shift was meant to do).
* Interrupts are checked before every instruction, not once a slice.
* Only the canvas's visible 640 x 400 window is kept. Each vblank clears the whole canvas, so nothing
  outside the window can ever reach the screen. The canvas is not part of a saved state, because a
  state is taken right after a vblank's clear.
* Palette reads give the raw 16-bit words as written.
* F0-F7 follow MAME's executing core (even clears, odd sets).
* The motion boards write a signature to the EEPROM at 0x3B0 with block 3 in the write command, then
  read it back with a read command that names block 0. The read goes on from 0x3B0, as on MAME's model
  (block bits take effect only ahead of an address byte). With the block taken from the read command
  instead, the boards stop on an EEPROM error screen.
* With that, ban_naru and ban_bldj match MAME's pictures exactly at every check from frame 300 to
  1800. The nine sets MAME leaves on a black screen stay black here too: their programs run from
  RAM and wait on interrupt levels (0, 1, 4 and others) that no known source raises, presumably timers
  or the sensor controllers.
* epo_dab2j matches MAME to within 3% up to frame 900, where ours shows its safety-warning screen and
  MAME's a white one. Both then wait on screens showing the drumsticks, with different backgrounds.
  The plain boards have no inputs wired in MAME either.
* None of these sets prints anything on the debug port in the first 1800 frames.

---------------------------------------------------------------------------------------------------

## 4. Found in the sets' own code (corrections to the sections above)

* **Paging.** Vector 0xC is a page-fault handler: HR5 holds the cause, HR25 the page (address >> 10), HR28 the
  256-byte block in it, HR24 and HR26 the entry's flags and index, and opcodes E8 and E9 drop and write an
  entry. Its pages are copies of the ROM at the same address, kept at RAM E000 (data) and F000 (code). So code
  at the low addresses always comes from the ROM, and only data below 0x10000 finds the RAM.
* **Logic immediates are signed:** U11 and U19 in 1.6 are K11 and K19.
* **Misaligned data addresses** are rounded down to the access's size.
* **DMA.** Control 3 copies without the interrupt, 7 with it. Status bits 0 and 2 are busy, bit 1 is done.
* **Timers.** Periods in CPU cycles at E210 and E218, controls at E220 and E221: bit 0 runs, bit 1
  acknowledges, bit 2 interrupts, bit 3 makes it acknowledge itself. Levels 10 and 5.
* **Levels.** 4 unknown (acknowledged at FC04), 6 the maths unit (acknowledged at E859), 8 the sensor's capture.
* **Sensor capture.** E241 = 2 starts it, E244 to E246 is the buffer, E24A the place reached, E232 the bit
  time. The packet is 1, 0, 1, six 6-bit numbers and 1. Timer 1 is the program's time limit for it.
* **Maths unit** at E800-E864: a 3 x 4 matrix at E800-E82C (16.16), source E860, destinations E862 and E864,
  count E85A, command E858, status E859 (bit 5 busy), result E85C.
* **Sound.** Read out of epo_ssk2's code at 0f5300-0f63fd; the others have the same.
  * The mixer ticks at clock / ((EA05 + 1) * (EA00 + 1)), EA05 being the voices less one. The clock is 98437488 on
    an NTSC board (the PAL code uses 97539613). EA04 is the volume.
  * EA0A: 40 | voice starts it, 80 | voice stops it, C0 | voice changes it as it plays: EA18 pitch, EA1B flags (bit 0
    lets the note go), EA1C and EA1D left and right. Bit 15 reads as busy. EA10-EA13 are the playing bits.
  * A voice has 64 bytes at C0010000: 02 and 06 the sample's address, 0E and 12 the loop's (0 for none), 16 the pitch
    (65536ths of a sample each tick), 1E and 22 the envelope's address, 32 and 33 left and right, 36 the release.
  * Samples are signed bytes, ended by 80. Envelopes are pairs of steps and change, ended by no steps; the level is
    16 bits.
  * Inferred: 480 envelope steps a second (EA02's 15360 Hz over 32, which makes the lengths those of instruments);
    the release as 256ths kept each step (key-off scales it so that more is slower); the overall loudness.
* **The screen.** E656 and E658 are the canvas position of its corner, E650 the dot's width (8 gives 640 dots,
  10 gives 512, 16 gives 320; 0 goes with 320), E644 = 2 an interlaced picture of twice the lines.
* **Display control E60A,** readable. Bits 8 and 9 turn list 0 and list 1 on: the vblank code tests them before
  sending each. Bit 6 is the board's, set for 50 Hz. Bit 5 is set by the program for a 50 Hz picture, bit 2 picks
  the short sprite entries.
* **List 0 is triangles,** 16 bytes each: bit 0 set for no texture, then three corners of 10 bits of y and 11 of
  x, three RGB555 colours, and the depth from the third colour's top bit up. E408 draws it.
* **Sprite scales** have four bits of fraction: bits 36-41 across, 42-47 down.
* **Short sprite entries:** x in bits 0-9 from 512, y in 10-18 from 256, depth in 19-25, bits 26-28 unknown.
* **Models:** a header of four pointers (points, normals, triangles, textures), four byte counts, then the counts
  of points, normals, triangles and lit triangles. A point or normal is three signed 10-bit numbers from bit 2
  up. A triangle has its corners' numbers where the list has positions. Every set carries the same 12-triangle cube.
* **Maths unit commands used:** 10 matrix x matrix, C transforms points, F rotates and lights normals, B colours
  lit triangles, E lights textured ones, 4D projects into list 0 and leaves the number kept in E85C, 11 is a
  square root.
* **Points** have eight bits of fraction, fewer by their low two bits (3 in epo_sskj). Normals don't scale. The
  matrix for points is 8.8 with 16.16 moves.
* **Projection.** E840 is the distance in dots, E848 and E84A the middle in half dots. C gives each point 8 bytes:
  the depth in 16.16, then y and x in half dots. 1, 2 and 3 are C in three steps (transform, divide, add the
  middle); 2's y and x count down and right (ban_naru's ground uses 2 alone). 7 turns directions (signed 10-bit z, y, x) by
  the nine-number matrix 0F uses and leaves z, y and x as three 1.15 numbers, six bytes each: ban_dbz copies them
  straight to E854, E852 and E850.
* **Light.** E84C is the light's strength, E856 what is there without it, E850-E854 point towards where it
  comes from (the other way round epo_sskj's ground is black). 31 is a
  colour's full brightness: this scale is a reading of the numbers, not checked against a real unit.
* **See-through colours.** Bit 15 lets what's behind through. The lowest bits of blue (4), green (2) and red (1) say
  how many sevenths; the rest of the colour is added. 8421 is nothing at all. From domfitad's own fade code at
  0187aa-01890e, which makes these colours, and its palettes at 907aaa, which hold each flag both ways.
* **Writes to the ROM read back.** domfitad stores a palette's address into a record in the ROM (02170b) and
  fetches it at 021743. Without that its flags take the wrong colours. A cache would do it; ours keeps 16 bytes.
* **Depth.** Both lists share one depth, so they're drawn together from the back. A list 0 entry's 12 bits cover distances up to 128, and a sprite's 7 or 8
  are their top bits. The XaviX logo's background has bits 30 and 31 of its last word set, and must lie behind the
  logo at 4064, so we count them as higher bits of its depth.
* **The lists take time.** dombikec starts both lists, then copies in the table of the pictures' addresses (E622),
  done 3000 cycles later. Drawing at once used the last picture's table and scrambled its sprites.
* **mfhr sets N and Z:** each set's angle code branches on a remainder right after fetching it.
* **Textured entries.** First colour: bits 0-7 the second corner's weight, 10-14 the light. Second: the pixels'
  place, as a sprite's bank (10-15) and offset in 32 bytes (0-9). Third: bits 0-5 the size's number, 7-14 the
  third corner's weight. Weights have six bits of fraction and hold the perspective.
* **Textures** are two triangles, each folded to half its height: the part past the middle line is turned round
  beside the rest. With E60A bit 2 clear, as in epo_dtcj, a 64-bit word is a block of 8 x 4 dots at 2 bits; the
  blocks at other depths are inferred. With it set, as in epo_ssk2, the lines are plain: 1, 2 or 4
  bytes long, or as many whole 64-bit words as they need (domfitad's clouds have three). The entry's bit 125 isn't what picks it: epo_dtcj's clouds have it clear and its sea set. Its use isn't
  known.
* **E859 bit 5** must read 0 when the unit is done: epo_ssk2 waits for it after writing 20 there.
* **epo_ssk2, epo_sskj and epo_dtcj** have the 24C08 on pins 16 (data) and 17 (clock).
* **The letter pad** (epo_dabj, epo_dab2j, epo_pabj) is 78 keys on pins 0-12, one for each pair of pins. The
  program drives one pin at a time (E200 mode 3) and looks for the other. Counted from 1 through the pairs 0-1,
  0-2, 1-2, 0-3 and so on, all three have: 5-7 the menu, 9-13 a to o, 15-19 ka, 21-25 sa, 27-31 ta, 32 the small
  tsu, 33-37 na, 39-43 ha, 45-49 ma, 51, 53, 55 ya yu yo, 57-61 ra, 63-66 wa, wo, n and the long mark, 38 and 44
  the voicing marks, 50 rubs out, 52 and 54 open the letters, 56 a space, 78 done (not in epo_dabj). The others
  did nothing where they were tried.
* **epo_dab2j's drums**: pins 16 and 17 are the left and right skins, 18 and 19 their rims.
* The other buttons found are in setKeys in src/xavix2/xavix2.c.

* **EC48** is the battery gauge: bits 0 and 1 set a level, bit 2 says the batteries give more. The programs step the
  level to find the edge, and show an empty battery when bit 2 never comes. We always give it.
* **The fitness base's buttons** (domfitad, dombikec) are a 32-bit register: pin 12 low takes them in, pin 21 gives
  one, low for held, and pin 11 rising moves on. Bit 0 is yes, 1 no, 2 up, 3 down, 4 left, 5 right.
  Bits 8 to 11 say what is plugged in (10 alone is the step mat; other values make the program talk to it over
  serial pins). Bits 12 to 15 are the mat's front pads from the left, 16 and 18 its back two (which is which is a
  guess), 17 and 19 nothing. dombikec opens a debug console on bit 4 at its first screen.
* **dombikec's bike** answers over a serial link: pin 15 low selects its receiver, which interrupts on pin 2 when
  ready; pin 12 is the clock, 11 data to it, 14 data from it, highest bit first. domfitad has the same code for
  things other than the mat. A command and its answer are two selections:
  * C1 00: who is there? 01 and a code from 1 to 7 (any will do). A first byte with bit 7 set lists several.
  * 02 and settings: the resistance and more, unread by us. Two bytes back.
  * 03 and a form (its low four bits): 0 the state, 1 a 16-bit number and the pulse, 2 all four bytes. Bit 7 of the
    state turns over with the pedals, one whole cycle a turn: the program times it (3000 / pictures = turns a
    minute). Bits 0 to 5 are buttons on the bike in the base's order. What the 16-bit number is isn't known.
  * Bits 5 and 6 of the first byte count set bits; the program never checks ours.
  * The race menu looks for the bike again every 128 pictures. Starting in the few pictures that takes leaves the
    race without it, which looks like the program's own fault.

### The wireless controllers (epo_dtcj, epo_ssk2, epo_sskj)

* An infrared receiver on pin 7, high at rest. E268 bit 3 lets its edges interrupt on level 2, E269 bit 3 picks the
  falling one, and writing 8 to E26A acknowledges. epo_ssk2 only turns E269's bit round, which must do the same.
* A cell is about 40000 cycles (406 us), from the times epo_dtcj and epo_sskj sample at and the lengths epo_ssk2 takes.
* **Six inputs** (epo_ssk2, epo_sskj): low for two and a half cells, then 14 cells: 1, /b0, /b1, b1 and (b0 or b2), /b2,
  /b3, /b4, b4 and (b3 or b5), /b5, b0^b2^b5, /(b0^b3^b4), b1^b2^b4^b5, /(b1^b3^b4^b5), 1. b0 and b1 are the bar
  being shaken, b2 its right grip (down in the menus), b3 its left (up). b4 and b5 aren't known.
* **Four inputs** (epo_dtcj): low for a cell, high for two and a half, then 12 cells: 0, /b0, b0 and b1, /b1, /b2,
  b2 and b3, /b3, b0^b2, /(b0^b3), b1^b2, /(b1^b3), 1. The inputs are leaning forward, back, left and right; holding
  forward chooses in the menus.
* How often a real controller repeats its code isn't known. Once a picture is enough for all three.
* **Timers.** E214 and E21C count up through the period. Writing the control with bits 0 and 1 set starts the period
  afresh.

### The hands' sensor (ban_naru, ban_bldj, ban_dbz, ban_db2j)

Each picture the program sets E235 bit 2, writes 2 to E241 and pulses pins 6 and 16. The chip records the sensor's
line into memory from E244 to E246 (16 bytes) and raises level 8, with E24A back at E244; timer 1 is the time-out.
The sets take about two samples a bit, first sample in the low bit: 1, 0, 1, six 6-bit numbers lowest bit first (x, y
and size of one hand, then of the other; size 0 is no hand; x grows to the right and y upwards), then 1, 0, 1. It is
the packet of the older chip's foot sensors.

On the pad the stick or the arrows move a hand, X, Y, L and R swing it, A pushes it forward and B brings up the other.
