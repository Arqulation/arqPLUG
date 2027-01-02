# Pen panel (SPG2xx, analog inputs)

Four units have a pen on a four-wire resistive touch panel. This comes from their programs' code. plugPens has what
each one's ADC reads at the picture's edges.

## The set of ten games

- Port B pins 0-3 power the panel one way or the other. The game takes three readings, using the top 9 bits of each.
- X is analog channel 1: 154 at the left, one step every 1.82 pixels.
- Y is analog channel 0: 160 at the top, one step every 1.4 pixels.
- The third is channel 1 with the panel powered across. 9 or less means nothing touches it.
- A place counts once it has held still for a few readings.
- The pad is port A pins 0-5, low when pressed: confirm, down, left, right, up and back. Holding pin 0 at power-on
  starts the factory test.
- Port C pin 11 is a PAL strap and pins 13 and 14 are an ID chip (docs/notes/serial-id.md).

In the menu, confirm picks the game under the pen, and starts it with the pen on the knob of the TV set. In arqPLUG the
stick slides the pen and A confirms. A touch on the screen does both: the pen goes down there and A follows 16 frames
later.

## The drawing studios

Three units share one routine. An interrupt steps it, each step setting port B and reading the ADC at the next:

| Port B | Channel | Reading |
|---|---|---|
| 0x1C | 0 | 199 or less with the pen down |
| 0x24 | 1 | X |
| 0x18 | 0 | Y |

- It checks that the pen is down before, between and after the two, and averages 16 places.
- One unit throws away the two lowest bits of each reading and the others don't, so its readings are four times larger.
- Port A pin 6 picks and draws, low when pressed. It may be a switch in the pen, so a touch in arqPLUG presses it.
- Two of them have arrows on port A pins 0-3. The third has none, and its port A pin 8 is a PAL strap.
- All three have key grids, where a key joins the pin it's read on to one driven low. The tables below have what each
  key does, as pin/pin across. Two of the boards' manuals name the same colours and tools, and each key was pressed in
  the free drawing page to match them up.
- Two colours pressed one after the other mix once the mix button is pressed. On the board with one grid that's a pin
  of its own, port C pin 15, which rests low and goes high. The manual has the pen stir there.
- The first key pressed in that board's free drawing page only wakes it: a colour does nothing and a tool may count as
  two keys. That's how its program reads them.

| Colour | Port C and port A grids | Two grids on port C | One grid on port C |
|---|---|---|---|
| Red | 1/4 | 1/4 | 0/5 |
| Blue | 3/4 | 3/4 | 1/5 |
| Yellow | 3/5 | 3/5 | 2/5 |
| Green | 1/6 | 1/6 | 2/4 |
| Black | 2/4 | 2/4 | 3/5 |
| White | 2/5 | 2/5 | 3/4 |
| Brown | 1/5 | 1/5 | 1/4 |
| Pink | 0/5 | 0/4 | 1/6 |
| Purple, or light pink on the second | 0/4 | 0/5 | 0/4 |
| Grey | 0/6 | | |
| Clear | | 0/6 | 0/6 |
| Mix | 2/6 | 2/6 | pin 15 |

The first board's tools are on port A and the others' on port C.

| Tool | Port C and port A grids | Two grids on port C | One grid on port C |
|---|---|---|---|
| Pencil | 3/12 | 7/12 | 0/8 |
| Marker | 3/14 | 9/12 | 1/7 |
| Brush, neon pencil or double pencil | 3/15 | 8/12 | 0/7 |
| Soft-tip pen or lipstick | 3/13 | 10/12 | 1/8 |
| Spray | 2/12 | 7/13 | 2/8 |
| Circle | 2/13 | 8/13 | 3/8 |
| Triangle or heart | 2/14 | 9/13 | 3/7 |
| Stamp | 1/12 | 7/14 | 0/9 |
| Paint | 1/13 | 8/14 | 3/9 |
| Camera | 1/14 | 9/14 | 1/9 |
| Background | 1/15 | 10/14 | 2/7 |
| Scene or frame | 0/12 | 7/15 | |
| Eraser | 0/13 | 8/15 | 2/9 |
| Waste bin | 0/14 | 9/15 | 0/10 |
| Menu | 2/15 | 10/13 | 1/10 |

The first board has no clear key: its port C 3/6 and port A 0/15 did nothing in the free drawing page. In arqPLUG mix,
eraser, waste bin and menu are L, R, Start and Select on all three. The colours are on the twelve buttons with L2 held
and the tools with R2, in the tables' order.

- Drawings are bitmaps in RAM on the board, a line table giving each line's place. MAME gives one unit no RAM, but its
  table points at `0x3F0000`, where the other unit by the same maker has 32K words.
