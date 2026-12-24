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
- Two of them have arrows on port A pins 0-3. The third has none, but has a grid of keys on port A (pins 12-15 by
  0-3) and one on port C (pins 4-6 by 0-3), and its port A pin 8 is a PAL strap.
