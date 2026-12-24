# Pen panel (SPG2xx, analog inputs)

One set of ten games has a pen on a four-wire resistive touch panel, plus a pad. This comes from the games' code.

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
