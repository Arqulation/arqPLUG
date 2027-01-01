# Open questions

Where sources disagree, numbered. Each stays open until a manual, a datasheet or a hardware test
settles it, or the maintainer decides it (under Decided, with why); none is settled quietly. Emulators are not
evidence (Arqulators' docs/STRUCTURE.md).

1. **µ'nSP points the Programmer's Guide (V2.6) leaves unclear.** The core takes the reading
   below for each; a hardware test or a game that depends on one settles it.
   - POP sets N and Z from the last register popped (page 69's note). The core reads POP as a run
     of LOADs, so a popped PC leaves the flags alone and RETF's flags are the popped SR's.
   - `Rd = [Rd++]`: the core lets the loaded word win over the pointer's step.
   - MULS: both pointers move on N words. Figure 1.29's text lost its layout and may say otherwise.
   - Interrupt entry takes 8 cycles on every ISA. Only 1.2's figure gives a number.
   - The OR forms of 1.2's multi-cycle shifts (ASROR, LSLOR, LSROR) leave C alone. The plain forms
     put the last bit shifted out in C, but the page names only ROL and ROR.
   - Encodings an ISA doesn't define run as 2-cycle no-ops.
   - SBC, NEG and XOR's opcodes (3, 6, 8) come from Table 1.9's order alone. The other ALU opcodes
     are confirmed by Sunplus's startup code and its assembled objects.
   - The `[A16] = Rd - Rs` form shares its layout with `Rd = Rs - [A16]`, and the guide's names
     don't say which field is the first operand. Settled by a game: it only reaches its title
     screen if the Rs field comes first in both forms, so `[A16] = Rs # Rd` and a store writes Rs.
2. **The SPG2xx's instruction set is taken as 1.1.** MAME calls it 1.0, but games depend on 1.1's
   behaviour: one jumps between pages with the 22-bit GOTO (the guide has 1.0's stay in its page),
   and with 1.0's cycle counts (pages 98-105) the Jakks games run slow against MAME, one booting 10
   frames off. Nothing yet depends on 1.1's other differences (PC and D:[Rs++] carrying into CS and
   DS). A timing test on the hardware settles the counts.
3. **PAL boards.** They run 312 lines at 50 Hz, a PAL television's frame, and 0x3d2b reads 1 on them
   (0 on NTSC). No document gives the chip's own line count or that register's value.
4. **Four Jakks games still differ from the reference shots at the 30-second mark.**
   - Two read a stick through the ADC. Run with the stick centred, MAME's own picture matches ours
     to within a frame; the reference shots were taken with the stick elsewhere.
   - One picks its scrolling background's direction from the random-number registers. They step on
     each read here, but no document says how the chip steps them, so the pick isn't checked.
   - One is within 2%: rain particles at a different point in their cycle.
5. **ADC inputs other than a stick's axes or a pedal** (wheels, touch panels, spare pins) rest
   mid-scale. MAME's input ports may rest some of them elsewhere. A pedal or plunger rests at 0 and
   follows the stick or D-pad pulled down.
6. **Guessed device details.** The flash chip's ID words, the serial chip and flash keeping their
   contents only for one run (not in save states either), the square-wave rates (docs/notes/pulse.md)
   and what the latched bank boards key on (docs/notes/banks.md) aren't from a datasheet or the
   hardware.
7. **The key chip's second byte and its first byte's bit 5** (docs/notes/key-chip.md) aren't known.
8. **The 100-in-1 and 200-in-1 boards' sequence chip** (docs/notes/sequence-chip.md): its answers,
   its value at power-up and how it keeps in step are guesses that pass every check found.
9. **The reply chip's other bits** (docs/notes/reply-chip.md): only the six the games check are known.
10. **Registers known only from the games' use**: `0x3d1b` reading timer B's count, the serial flash
    setup's start bit and ready flag, and a wireless receiver's data-ready pin resting low.
11. **Two games reach a screen later than the reference.** MAME reads `0x3d2b` as non-zero on NTSC
    boards: it sets its PAL flag only for PAL boards and otherwise never initialises it. One game times
    its screens by that register (17 ms a frame on NTSC, 20 and 21 on PAL), so its logo runs longer
    here. With the register forced to 1 it follows MAME until it formats its EEPROM, and from there
    the 93C66's write time decides how long the format takes. The other game's demo runs 31 frames
    behind; forcing the register brings it closer (26% of the picture different, down to 18%) but
    doesn't make it match.
12. **Cartridges.**
    - Three GameKeys are listed with no EEPROM. They save to the base unit's where it has one, since
      a game expects one, but no document says where they save. MAME reports a failed EEPROM read on
      one key that does have a 24LC04; ours reads it without trouble.
    - The storybook unit's cartridges wait on a device on port C that MAME doesn't know either: the
      game sends it a value through the serial interface and times a square wave it puts on pin 10,
      stepping the value until the period is right. Most of them stay on a black screen here.
    - The video unit has a device on the I2C block that reads back what was written to it (MAME
      thinks it may be the camera). It's taken as 256 bytes of memory.
    - The exercise bike's inputs are random in MAME; ours rest at their idle values, and one of its
      cartridges waits on them with a black screen.
13. **SPG110** (docs/notes/spg110.md). There's no datasheet; everything comes from MAME, which marks
    every SPG110 set as not working.
    - The colours come from a model fitted to MAME's measured table, not from the table itself.
    - The I/O block's interrupt lines, the video DMA's 20 µs and the sound block's 16-bit-only
      channels are MAME's choices. The line scroll and horizontal compression RAM are kept but not
      used in the picture, as in MAME.
    - Against MAME's pictures over 30 seconds, most sets match at every point. Where they part, a
      random pick differs: a drawing game's colours, an animation, a pinball demo's ball, a tennis
      demo's camera.
14. **GPL16250** (docs/notes/gpl16250.md). The GPL162002A/003A guide covers the system blocks this chip
    shares with it; the picture unit and the board wiring come from MAME.
    - The machine is timed against a fixed 96 MHz, the CPU's top speed. The cycles an instruction takes
      at a slower clock are a multiple of that.
    - The system DMA runs at once. Its external-request mode isn't done.
    - The sound block's interrupts go to IRQ4, as MAME has it, or to FIQ with bit 2 of `0x78a6`
      (P_INT_Priority3) set. Only the games say so: the ones that set the bit have their handler on FIQ
      and none on IRQ4.
    - Vblank also sets video interrupt status bit 11, the frame's end, as MAME does. Some games skip
      most of their vblank work without it.
    - The banked window's bank (`0x7810`) starts at 1, MAME's value: games fill their heap through it
      without setting it.
    - The manual ADC (`0x7961`, `0x7962`) converts at once and reads full scale on every channel, as
      MAME has it. Games read their battery level there.
    - A line-map layer's line addresses take their top bits from the attribute map, and control bit 7
      makes its lines 16-bit colours, from MAME. No game here uses the table: all that have such a
      layer set `0x707f` bit 6, and get one block of picture.
    - 25-bit palette entries are cut to the picture's 15 bits.
    - `0x78fb` bit 8 turns over on each read, as in MAME. The guide doesn't have this register.
    - RTC flags set only when their interrupt is enabled. The guide doesn't say either way.
    - The SPI bus has nothing on it except a boot flash or a remote's radio, so reads give `0xff` elsewhere. Some boards have an accelerometer there,
      which MAME feeds with random values.
    - Sprite blend levels use their 6-bit value out of 63; MAME halves it to 5 bits.
    - `0x703a` bit 4 is taken to turn on two things one game needs, which the guide and MAME don't have: each
      sprite picks the second 256 colours with bit 7 of its second-bank word, and in the 2.5D mode it is
      stretched over its four corners. Other games set the 2.5D mode without that bit and leave the corners
      unwritten, so their sprites are drawn flat. How the corners' Y bits are packed was worked out from
      flat sprites, so stretched ones are untested.
    - One handheld board takes its sprite colours from the first 256 even with `0x703a` bit 0 set, as
      MAME has it; nothing in its registers says why.
    - SDRAM sits on CS1 only on the boards MAME gives a ROM and RAM. The other boards see the ROM
      repeating across the whole chip-select space.
    - NAND boards boot through the chip's own boot ROM, which has to be beside the set. Its fuse word
      (`0x7ae2`) reads `0x0300`, as MAME has it, and port E's top two pins read low, which the boot ROM
      takes as booting from NAND.
    - The NAND controller: the count of address cycles comes from bits 9-12 of `0x7855`, which fits the
      boot ROM and the games; the flash answers with Toshiba or Samsung IDs that the boot ROM and games
      accept; programs and erases are ignored; the ECC check always passes.
    - Nobody has read out the GPL16258VB's boot ROM. Those boards start the way the GPL16250VA's boot ROM
      is seen to: clock, chip selects and program from the flash's header, and vectors pointing at the
      jumps the program copies to RAM. The copy skips the register area.
    - Some boards have a USB socket. Its sense pin rests low, for no cable; with it high the program
      stays in its USB mode.
    - Timers A-D follow the guide's chapter 7. With both sources set to clocks the timer counts at the
      slower one; the guide doesn't say.
    - Frame-buffer mode isn't in the guide or MAME; it's built from what the games do. With P_PPU_Ctrl
      bit 7 set, writing 1 to `0x707c` draws the layers and sprites into the buffer at `0x707a` in one
      go, and the TV shows the buffer at `0x7078`. `0x707c` then reads bit 14 (still drawing) for 5 ms
      and bit 15 (ready) after. The time is a guess; games keep the same pace from 2.5 to 10 ms.
    - The end of a drawing sets no interrupt status bit of its own. Bit 11 comes only at vblank, as MAME has
      it, and some games ask for their next picture then, so they draw one a frame. Setting it as each
      drawing ended made one of them run several times too fast and left another black.
    - Vblank sets bit 11 as well. One game in this mode waits for the bit
      without ever asking for a picture.
    - The light-gun games read a small camera on the sensor port (`0x7090` on). Their code only accepts
      small bright spots, so the camera here sees two, side by side, which the stick moves. Each pixel
      is a word with its brightness in the top byte. The spot size and spacing are guesses.
    - Those games read three buttons on port A bits 1, 0 and 2, high when pressed. MAME gives them
      another board's inputs; the bits come from the games' input code.
    - SPI flash boards: the flash answers with Macronix's ID whatever its maker, because the boot ROM
      takes only `0xc2` and `0xd2`. "No NAND" is a ready bit (`0x7850` bit 15) that never sets. The RAM
      sizes come from the chip selects in the flash's header. Their ports read high with nothing pressed.
      The buttons (SPI_BUTTONS in tools/mksets.py) come from the pins each program tests and from pressing
      them, so which one is up, down, A or B is partly a guess.
    - The touch panels and printed sheets are key matrices. Which row and column is which comes from what
      each spot opens. The two panels' pictures are sideways, for a unit held upright; they aren't turned
      here, and a touch goes by the picture as shown.
    - The accelerometer on one board is taken as a Bosch BMA250 lying flat until the stick tilts it. Which
      way each axis points is a guess. Its game needs swings of more than 1 g, so a quick move of the stick
      adds a jerk that dies away over a few frames; how strong is this emulator's choice. The same unit has
      a reel, two contacts a quarter step apart on port E's pins 6 and 7, which R winds in and L lets out at
      four quarter steps a frame.
    - Six boards' save EEPROMs, which MAME leaves out, are taken as 24C16s. One only starts if it was formatted at
      the factory, so a new one gets the header its program looks for. One asks for block 7, which a smaller chip strapped to
      that address would also answer.
    - A tile layer with control bit 7 set and bit 0 clear is taken as RGB565 tiles, each map entry the
      tile's word address with the top bits from the attribute map, and no transparent colour. One game uses
      it; the guide and MAME don't have it.
    - Two SPI flash games' vblank handler waits for the frame-end interrupt (bit 11), which comes in on the
      line it is already handling. On those boards (FRAME_END_WAITERS in tools/mksets.py) the interrupt is
      let in while the handler runs. What allows that on the real chip isn't known.
    - The raster-line interrupt (status bit 1) comes when the beam reaches the line in `0x7036`.
    - One board has a camera on port B's I2C lines and a guard chip on port A. The camera shows a plain lit
      wall with a dark hand that follows the stick. The guard chip's pulse timing fits what the program
      accepts, not a datasheet.
    - `0x78a3` (P_INT_Status3) isn't in the guide. It reads bit 2 for the sound block, the bit that sends
      it to FIQ in P_INT_Priority3; one game's handler loops for good if bits 2-0 read 0.
    - One gun game's gun is on the serial port and aims through the light pen registers. Two of its buttons (bits 2
      and 4 of its report) aren't identified.
    - `mobigof`'s menu answers touches, but which way down goes isn't checked, nor any cartridge in it. `mobigos` is
      black: its second flash isn't dumped.
    - `pocketmr`: its camera gives no picture, which only what looks like a test screen asks for. Which way its motion
      sensor's Y axis points, for leaning left and right, isn't checked. In its photo app the creatures can be found and
      centred, but none has been caught in a picture yet.
    - `pdcm2`: which way its motion sensor's axes point isn't checked, and its camera is untried. What its key on port D
      pin 12 is called isn't known: alone it does nothing in the menu or the one game tried, so it has no button.
    - The toy stand: the toys' order on L and R follows the numbers their bases give, 1 to 6, and 7 isn't used. How
      long a real one takes to lock in after its number shows isn't known; a second works every time.
    - `airobo` is set up and opens its first page. It listens for speech, and what its camera and microphone should give
      it isn't checked. Its SD card slot is empty.
    - Which way down one cartridge handheld's touch screen counts isn't checked: its menu is the same above and below the
      middle. One's dump of 2 MB, where the others have 8, is probably short.
    - Turned layers (control bits 5 and 6) come from one game, which sets both pairs of points the same. Which pair is
      the layer's and which the screen's, and which way it turns, are guesses.
    - The wireless remote answers half a millisecond after it is asked. Its ID and resting tilt are made up, only the
      first player has one, and its second half isn't plugged in.
    - The light gun's wireless chip isn't identified; only the packets are known.
    - An SDA change with SCL high isn't taken as a start or stop while the chip itself holds the line low. One
      program's reads need that.

15. **Buttons MAME leaves blank** (OWN_BUTTONS in tools/mksets.py) come from the pins a program tests and from
    what each does on screen. Which is which on the real unit is a guess.
    - The music camera (docs/notes/camera.md) gets a hand the stick moves, not a camera picture.
    - The pulse sender's timing (docs/notes/pulse-sender.md) is the middle of what its program accepts, and what its
      bits 0 to 3 are isn't known.
    - The learning unit with its own keyboard has a dozen of its keys on buttons, enough to reach and play its
      activities but not to type a name.
    - The talking toy hears its words from buttons (docs/notes/voice.md), not a microphone.
    - Units with more keys than buttons (the globe, the phone, the drawing studios) have the rest on the same twelve
      buttons while L2 is held, or R2 for a third set (KEYS in tools/mksets.py).
    - The touch panel's strengths (docs/notes/touch-panel.md) are made up to suit the games' own thresholds.
    - The drawing studios' pens work (docs/notes/pen-panel.md). What each key on the one with two grids is
      called isn't known.

16. **SPG29x.** A handheld with a camera shows its picture on its own LCD, from the picture unit and past the TV
    encoder's fade. Its camera view is black here: no camera picture is given to it, and its photo games aren't checked.
17. **VT1682** (docs/notes/vt1682.md).
    - The organiser's second controller isn't dumped. Its handshake and clock follow what the program sends and waits
      for. The commands for pictures from a computer are answered but not checked.
    - The keyboard toys' section keys, signs and shift lock aren't placed; the mouse reaches every section.
18. **XaviX.** The dance mats' and motion sensors' inputs of the newest boards aren't done, and the drawing board's
    buttons aren't named. The fishing rod casts and reels, but no catch
    has been seen.
19. **XaviX 2.** All twelve sets draw and have controls. Still to do: dombikec's pulse and handlebar buttons, a fight in
    ban_db2j, and domfitad's clock.

## Decided

- **C only** (the maintainer, 2026-12-16): no C++ anywhere in the build.
- **The NES-on-a-chip sets (VT0x/VT3x) go to arqNES** (the maintainer, 2026-12-16): they're NES hardware with
  extensions. VT1682 isn't NES-compatible, so it stays here.
- **The µ'nSP stays in arqPLUG** (the maintainer, 2026-12-16: "whatever is cleanest, easiest to maintain, and
  most organized"). No other emulator uses it. It's written in the shared-core style, so it can move
  to Arqulators unchanged if one ever does.
- **MAME 0.289 is the picture reference**, run as a libretro core, not built here (the maintainer, 2026-12-16).
