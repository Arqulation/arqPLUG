# arqPLUG

A libretro core, with its own standalone app, for plug-and-play TV games on ARM and x86 handhelds. It
starts with Jakks Pacific's games on Sunplus's SPG2xx chips and goes on to the other plug-and-play chip
families: SPG110, GeneralPlus GPL16250, XaviX, Elan, VT1682, SPG29x and GeneralPlus's ARM chips.

## What runs

- **SPG2xx**: Jakks Pacific's TV games and most other units on these chips, with picture, sound and
  saves. Sticks, wheels, pedals and touch pads work, and so do the units whose ROM is switched in banks.
  Cartridges from MAME's software lists load too.
- **SPG110**: runs, with picture, sound and saves.
- **GPL16250**: partly. Boards that boot from ROM, or from NAND flash, mostly run, and so do the
  handhelds. The light-gun games run, but the gun's camera is a stand-in that the left stick aims.
  Boards that boot from SPI flash load, and most reach a title screen or menu. Touch panels work with a
  mouse, a touch screen or the left stick and A. Some buttons may be in odd places. Some NAND boards stop
  before their title screen.
- **XaviX, Elan and VT1682**: most sets run. A few with dance mats or motion sensors start but can't be played yet.
  The units with a keyboard take the computer's.
- **SPG29x and GeneralPlus's ARM chips**: most of the sets with a complete dump run.
- **The cartridge handheld on the GPL16250**: its cartridges run with their touch screen and keyboard.
- **The handheld on MagicEyes' Pollux**: it and its cartridges run, but the chip is a heavy one: full speed takes a fast
  handheld.
- **Sega Toys' Beena**: it, its cartridges and the two units made from it run, music included, and with a cartridge's page
  scans in its archive its book is shown. Card readers work too. A second pen isn't there yet.
- **Smaller families**: a 68000 board, a few Z80 boards and some one-off chips.

Where a game still differs from MAME, and what isn't known about the hardware, is in docs/OPEN.md. The
plan is in docs/PLAN.md.

## Controls

The left stick presses the D-pad too (Left Stick as D-Pad, under Input, on by default). On a unit with a stick,
wheel, pedal, light gun, mouse, touch panel, camera or tilt of its own, the left stick works that instead.

On the sets with two light guns, two rackets or two swords, the second controller is the second player's: its left stick
and A for a gun, and the same buttons as the first player's for the others. A racket serves with L, which tosses the ball,
and a swing (X or Y) half a second later. A sword's trigger is B.

On a unit that is both tilted and touched, the stick tilts it and A touches where the stick points. Hold B to keep the
unit still while you pick the spot.

On a handle with a motion sensor, the stick tilts it. If it has a D-pad too, L and R flick it left and right and X flicks
it forward, to punch, jump or swing a sword.

On the gun with a clip, B is the shield and X takes the clip out. Letting go puts it back, which reloads.

On the cartridge handhelds B is Home, Y is Help, X the brightness, L and R the volume and Start Enter.

On a console whose toys stand on top, R puts the next toy on and L the one before. It starts with none.

On the exercise bike, R pedals forward and L backward, and the left stick turns the handlebar. The D-pad is the bike's own
small stick, X its bottom middle button, which starts a ride, and A, B, Y and Start the other four. Choosing the
stop sign in a ride's menu switches the bike off, and any button switches it on again.

On the storybook, A, B, X and Y are its colours from the top, left and right turn the page and Start is its menu. When
you've chosen to read alone, up and down turn its wheel, which moves from word to word, and Select says the word. L or R
slides its switch, which asks whether to go on without the TV. Smooth Speech, under Audio, takes the robotic edge off its
voice.

On a drawing board, the stick, the mouse or a touch moves the pen and A draws. L mixes the last colours pressed, R is the
eraser, Start the waste bin and Select the menu. Hold L2 for the colours: up red, down blue, left yellow, right green, A
black, B white, X brown, Y pink. Hold R2 for the tools: up is the pencil, down the marker, and the rest follow.

On the Beena, L and R turn the book's pages and Select moves the pen from the tablet to the book, which is then shown
with the television's picture small in a corner. Touch or the mouse puts the pen down where it is; the left stick moves
it and A presses it. The D-pad is the left pad, or the right one with L2 held, and B and Y are the red buttons.
Where there is a card reader, hold R2 to hold a card: L and R take another and A pulls it through the reader.

On the learning station with a cordless keyboard and mouse, the left stick is the mouse and A its button. The D-pad is the
arrows, B Esc, X Help, Y the instructions, L Backspace, R the space bar, Start Enter and Select the main menu.

A unit with a keyboard or keypad of its own takes the computer's keyboard. With only a controller, L3 opens one over
the picture (On-Screen Keyboard, under Input, on by default). Each stick moves over half of it and L2 and R2 type, or
use the D-pad and A. Y holds a key down, X deletes and Start enters. Without sticks, set Two-Thumb Typing to Buttons: the
D-pad moves over the left half, A, B, X and Y over the right, and L and R type. On a touch screen, touch the keys. The
unit gets nothing from the controller while the keyboard is open. Keyboard Opacity sets how much of the picture the keys
hide (10% to 100%, 50% at first), and Keyboard Position puts the keyboard at the bottom (at first) or the top. R3, or the
arrow in its corner, moves it to the other end. Keyboard Typing Buttons picks which buttons type: L and R, or L2 and R2.

## Games

arqPLUG plays MAME 0.289's sets: a set's .zip or .7z, split, merged or non-merged. A clone's archive
finds its parent's in the same folder. Files are matched by their CRC, so a renamed archive still loads.

GPL16250 boards that boot from NAND or SPI flash need the chip's boot ROM, MAME's `gpl16250va.zip`, in the same
folder as the set.

Cartridges from MAME's software lists (Jakks GameKeys and the other SPG2xx units' cartridges) load the
same way: open the cartridge's archive on its own. Its ROM replaces the base unit's, so the base unit's
archive isn't needed. XaviX, `mobigo`, `didj` and `beena` cartridges run beside the console's own program, so those need
the console's archive in the same folder.

## Building

    git submodule update --init
    cmake -S . -B build
    cmake --build build --target arq_plug_libretro

This makes `arq_plug_libretro.so`; `libretro/arq_plug_libretro.info` goes in RetroArch's info
directory. For the standalone app (SDL2), configure with `-DARQ_PLUG_APP=ON` and build the
`arq_plug-app` target. The build is C only. `tools/mksets.py` makes the set table (`src/sets.inc`,
`src/regions.h`) from a MAME source tree.

## Legal

- **Your own games.** arqPLUG comes with no games and doesn't download any. Play only games you own,
  dumped from your own hardware. arqPLUG doesn't support or promote piracy.
- **Independent.** arqPLUG is not affiliated with or endorsed by Jakks Pacific, Sunplus, GeneralPlus,
  SSD Company, Elan or V.R. Technology. Their names are their owners' trademarks.
- **Written from scratch.** No code is copied from another emulator.

## License

GPL-2.0-or-later. See LICENSE.
