# arqPLUG

A libretro core, with its own standalone app, for plug-and-play TV games on ARM and x86 handhelds. It
starts with Jakks Pacific's games on Sunplus's SPG2xx chips and goes on to the other plug-and-play chip
families: SPG110, GeneralPlus GPL16250, XaviX, Elan and VT1682.

**Early days.** SPG2xx and SPG110 games run, with picture, sound and saves. GPL16250 games that boot
from ROM have started to run, and so have some that boot from NAND flash; the ones on SPI flash don't
yet, and nor do the other chip families. The plan is in docs/PLAN.md, and what isn't known yet is in docs/OPEN.md.

## Games

arqPLUG plays MAME 0.289's sets: a set's .zip or .7z, split, merged or non-merged. A clone's archive
finds its parent's in the same folder. Files are matched by their CRC, so a renamed archive still loads.

GPL16250 boards that boot from NAND flash need the chip's boot ROM, MAME's `gpl16250va.zip`, in the same
folder as the set.

Cartridges from MAME's software lists (Jakks GameKeys and the other SPG2xx units' cartridges) load the
same way: open the cartridge's archive on its own. Its ROM replaces the base unit's, so the base unit's
archive isn't needed.

## Building

    git submodule update --init
    cmake -S . -B build
    cmake --build build --target arq_plug_libretro

This makes `arq_plug_libretro.so`; `libretro/arq_plug_libretro.info` goes in RetroArch's info
directory. The build is C only. `tools/mksets.py` makes the set table (`src/sets.inc`,
`src/regions.h`) from a MAME source tree.

## Legal

- **Your own games.** arqPLUG comes with no games and doesn't download any. Play only games you own,
  dumped from your own hardware. arqPLUG doesn't support or promote piracy.
- **Independent.** arqPLUG is not affiliated with or endorsed by Jakks Pacific, Sunplus, GeneralPlus,
  SSD Company, Elan or V.R. Technology. Their names are their owners' trademarks.
- **Written from scratch.** No code is copied from another emulator.

## License

GPL-2.0-or-later. See LICENSE.
