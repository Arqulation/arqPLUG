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
  port C.
- **Controllers**: pads with analogue sticks on some, and one wheel read through the ADC.
