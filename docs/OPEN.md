# Open questions

Where sources disagree, numbered. Each stays open until a manual, a datasheet or a hardware test
settles it, or Jake decides it (under Decided, with why); none is settled quietly. Emulators are not
evidence (Arqulators' docs/STRUCTURE.md).

Nothing yet.

## Decided

- **C only** (Jake, 2026-12-16): no C++ anywhere in the build.
- **The NES-on-a-chip sets (VT0x/VT3x) go to arqNES** (Jake, 2026-12-16): they're NES hardware with
  extensions. VT1682 isn't NES-compatible, so it stays here.
- **The µ'nSP stays in arqPLUG** (Jake, 2026-12-16: "whatever is cleanest, easiest to maintain, and
  most organized"). No other emulator uses it. It's written in the shared-core style, so it can move
  to Arqulators unchanged if one ever does.
- **MAME 0.289 is the picture reference**, run as a libretro core, not built here (Jake, 2026-12-16).
