# Keyboard

The V-Tac computer-style boards with a reply chip also have a PS/2 keyboard on port C: C0 is its clock
and C1 its data. Either side pulls a line low; released, it reads high. Ours follows the standard PS/2
keyboard protocol, which the games' own code matches.

- The keyboard drives the clock at 10 kHz. To send a command, the game holds the clock low, pulls data
  low and lets the clock go. The keyboard then clocks in a start bit, 8 data bits (low first), odd
  parity and a stop bit, reading each as the clock falls, and holds data low over a twelfth clock to
  acknowledge.
- Sending, the keyboard pulls data low for the start bit, then puts each bit on data as the clock falls.
  The game reads it once the clock is high again. A game holding the clock low stops it; the byte goes
  again once the clock is let go.
- It answers 0xFF (reset) with 0xFA and 0xAA, 0xF2 (read ID) with 0xFA, 0xAB and 0x83, 0xEE with 0xEE,
  and anything else with 0xFA.

At start the games reset the keyboard and turn it on. Keys aren't wired to Plug's buttons yet.

## A keyboard and mouse of the unit's own

One learning unit has its keys on a plain grid: port C pins 0-10 go low one at a time and port B pins 1-7 read the
keys, low when pressed. Eight more, the arrows for two players, are on port A pins 0-7, low when pressed.

Its mouse is on port A as well: pins 8-9 are the phases across, 10-11 the phases down (0, 1, 3, 2 going right or
down), and pin 12 is its button, high when pressed. The program takes a step in the key change interrupt (`0x3D22`
bit 7), so each change of a phase raises it. How fast the stick moves it here is made up.
