# Plan

arqPLUG emulates plug-and-play TV games, the self-contained controllers that plug straight into a TV.
It starts with Jakks Pacific's and goes on to the other chip families MAME runs. V.R. Technology's
NES-on-a-chip sets (VT0x/VT3x) belong in arqNES instead. arqPLUG is written from scratch in C and laid
out like the other Arqulation emulators.

## The families

MAME 0.289's plug-and-play drivers (`src/mame/tvgames`, and the VT drivers in `src/mame/nintendo`)
hold 929 sets. Grouped by the chip inside:

| Family | CPU | Sets | Jakks | Not working in MAME |
| --- | --- | ---: | ---: | ---: |
| V.R. Technology VT0x/VT3x (NES on a chip): in arqNES | 6502 (2A03-like) | 252 | 0 | 112 |
| Sunplus SPG2xx | µ'nSP 1.x, 16-bit | 228 | 72 | 43 |
| SSD Company XaviX | 6502 with extra opcodes | 172 | 0 | 129 |
| GeneralPlus GPL16250 / GPAC800 | µ'nSP 2.0 | 69 | 27 | 69 |
| GeneralPlus ARM parts (GPL32612, GP327902, GPM453x) | ARM | 66 | 5 | 66 |
| Elan EU3A05, EU3A14, EP3A19A | 6502 | 36 | 1 | 30 |
| V.R. Technology VT1682 | 6502, plus a sound 6502 | 26 | 0 | 5 |
| Sunplus SPG110 | µ'nSP 1.x | 21 | 17 | 21 |
| Sunplus SPG29x | S+core (32-bit) | 14 | 2 | 14 |
| SSD Company XaviX 2 | its own 32-bit CPU | 12 | 0 | 12 |
| One-off chips (10 drivers) | various | 33 | 0 | 31 |

"Not working" is MAME's flag. SPG2xx's other 185 sets carry only imperfect flags, mostly for sound.
Every Jakks SPG2xx set that MAME runs is playable.

Cartridges come from MAME's software lists:

| List | Entries | Used by |
| --- | ---: | --- |
| `jakks_gamekey_dp`, `_dy`, `_mv`, `_nk`, `_nm`, `_sw`, `_wp` (GameKeys) | 16 | Jakks SPG2xx GameKey Ready sets |
| `ekara_cart` | 242 | XaviX |
| `evio`, `gcslottv` | 23 | XaviX |
| `super_tv_pc_cart` | 7 | XaviX 2002 |
| `smarttv_cart`, `telestory_cart`, `vii`, `icanguit`, `icanpian` | 53 | SPG2xx |
| `mobigo_cart` | 47 | GPL16250 |
| `hyperscan_card` | 445 | SPG29x |

None of these systems has a No-Intro DAT. MAME's set and software list names are the only naming, so
arqPLUG uses MAME's.

## Order

1. **Jakks Pacific on SPG2xx**: the 68 sets on `spg2xx_jakks`, `spg2xx_jakks_gkr` and
   `spg2xx_jakks_sharp`, then the GameKeys, then the TV Touch sets.
2. **The rest of SPG2xx**: the other makers' boards on the same chip, and its cartridge lists.
3. **SPG110**: the same CPU with a different video and sound block (17 Jakks sets).
4. **GPL16250 / GPAC800**: µ'nSP 2.0 (27 Jakks sets). MAME runs none of these yet, so this part has
   the least to check against.
5. **XaviX**, then **Elan** and **VT1682**. VT1682 is a 6502 machine with its own video and a sound
   6502. It isn't NES-compatible, so it stays here.
6. Later, maybe never: the GeneralPlus ARM parts, SPG29x, XaviX 2 and the one-off chips.

SPG2xx comes first: it holds most of Jakks's sets, MAME's notes on it are the fullest, and SPG110 and
GPL16250 build on it.

## How it's written

- **Laid out like arqPCKT**:
  - `src/plug.c` and `src/plug.h` for the machine choice and set loading.
  - `src/<family>/` for each chip family, so `src/spg2xx` first.
  - `libretro/libretro.c` and `arq_plug_libretro.info`.
  - `app.cmake` for Arqulators' standalone app, with the Mustard accent.
  - `tests/plugrun.c` for headless runs, and `tests/coretest.c`.
  - `docs/OPEN.md` for the disagreements, and `docs/notes/` for hardware notes in our own words.
- **Arqulators as the `arqulators/` submodule**, pinned to one commit. Its rules apply
  (`docs/STRUCTURE.md`): state is one flat struct, every loaded state is checked, and so on.
  - Core options are laid out as Arqulators' `docs/OPTIONS.md` says, checked with `optcheck`.
  - Controls are named for RetroArch's remapping.
- **C only.** Nothing in the build is C++. These are 2D machines, so the app draws with SDL's
  renderer, as arqPCKT's does, and doesn't need Arqulators' `gfx/`.
- **One core** (`arq_plug_libretro`) and one app for every family, as with arqMDL and arqCLSC. The
  machine is chosen from the set.
- **Sets load the way arqCADE's do.**
  - Each ROM is found by its checksum (the zip's CRC32, plus SHA-1 where it's known), never by its
    file name.
  - The loader looks in the set's zip, then its parent's, and accepts split, merged and non-merged
    sets, as `.zip` or `.7z`.
  - The set table is generated from MAME's drivers by a tool kept in `tools/`. It holds set names,
    parents, ROM regions and checksums only, never titles.
- **From scratch.** MAME is read for notes only, never copied or translated. That covers its BSD-3
  drivers and its µ'nSP core, which is GPL-2.0-or-later. Datasheets and manuals come first where
  there are any. Where they disagree with MAME, the entry goes in `docs/OPEN.md`.
- **Heuristics follow the house standard.** They apply to every set alike, are bounded and cheap, and
  are saved in states. No rule is keyed to one set.

### The CPUs

Shared code must not make an emulator that already uses it any slower.

- **The µ'nSP stays in arqPLUG, in `src/unsp`**, since no other emulator uses it. It is written the
  way Arqulators' shared cores are, so it can move to Arqulators' `cpu/unsp` unchanged if a second
  emulator ever needs it:
  - one include file, with the bus as macros from the machine;
  - one flat state struct;
  - the ISA 1.0, 1.1, 1.2 and 2.0 variants as compile-time switches.
  - A recompiler, if speed needs one, follows arqGBA's layout.
- **Arqulators' `cpu/m6502`** for XaviX, Elan and VT1682. XaviX's extra opcodes and banked
  addressing, and the VT1682's missing decimal mode, become new switches. The emulators already on
  that core are measured no slower before the change lands.
- **Arqulators' `cpu/arm`**, if the GeneralPlus ARM parts ever come.

## References

- MAME 0.289's plug-and-play drivers, chip devices, CPUs and software lists, read for notes only.
- Sunplus's and GeneralPlus's published manuals and datasheets: the µ'nSP Programmer's Guide
  (V2.6) and instruction set summary, and the GPL162xx and SPG290 programming guides. No SPG2xx
  register manual is public, so its registers come from MAME's notes.
- **The picture reference is MAME 0.289**, run as a libretro core through Arqulators' `retrorun`.
  Each set's zip goes in a folder of its own, and the core is run with the options
  `mame_softlists_enable=disabled` and `mame_media_type=rom`. Otherwise MAME's libretro core reads
  the folder's name as a system.

## Testing

- **Runs**:
  - `plugrun` writes pictures at set frames and a sound hash, with a fixed button script, as the
    other runners do.
  - Sweeps are staged (10, 20, 50, then all).
  - Runs are on x86 and ARM handhelds (64-bit and ARMv7).
- **Pictures are compared with MAME's** from the same frames and the same button script.
- **The µ'nSP is checked instruction by instruction** against the manual, and fuzzed against its own
  interpreter once there is a recompiler.

## Milestones

1. The skeleton: set loading by checksum, the SPG2xx memory map, a black picture, `plugrun`, the
   libretro core.
2. The µ'nSP (ISA 1.0 and 1.1) in `src/unsp`, with its tests.
3. SPG2xx video (tile layers, sprites, palette), timers, interrupts and inputs, until the first
   Jakks set reaches its title screen.
4. SPG2xx sound and DMA, I2C EEPROM saves, then every Jakks SPG2xx set swept.
5. GameKeys and the rest of SPG2xx.
6. SPG110, then GPL16250 (µ'nSP 2.0).
7. XaviX, Elan and VT1682.
8. Options, controls, states, timing on ARM handhelds, then releases.
