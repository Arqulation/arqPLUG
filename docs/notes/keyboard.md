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

## A cordless keyboard and its mouse

One learning station, sold in three languages, is run from a desk: an infrared keyboard and a mouse, whose receiver
talks to the UART at 4800 baud. Everything here comes from the program's own code and from pressing each code.

- A packet is two bytes, the first with bit 7 clear and the second with it set. Together they make a word; bits 14-13
  have to be 01. Twelve bits of it count: the second byte's low seven, then the first's low five.
- With bit 10 set it's the mouse: bits 9-5 are how far it went to the right and 4-0 how far down, both signed.
- With bit 10 clear it's a key: bits 6-0 are its code, 0 for none held. Bits 8 and 9 are clear while a shift is held, and
  the program treats both nearly alike; only bit 8 is used here. What bit 11 is for isn't known.
- A held key's packet comes again and again. The program makes its own repeat from that, by its clock.

The codes follow the keys' places, so one set of them gives three layouts. By the French one: 1 Esc, 2-8 the digits 1-7,
16, 15 and 14 are 8, 9 and 0, 13 and 12 the two after them, 11 Backspace, 10 Delete, 18-24 A Z E R T Y U, 32, 31, 30 I O P,
29 and 28 the two after them, 34-40 Q S D F G H J, 48, 47, 46 K L M, 27 the one after them, 9 Enter, 49-54 W X C V B N,
55, 56, 45, 44 the four after them, 70 Space, and 26, 43, 42, 41 the arrows up, left, down and right.

64 is the mouse's button. 63 goes to the main menu, 60-62 open three of its activities, 66 shows the instructions, 69 is
Help, and 71 is the notepad's page of signs. The other codes did nothing in the menu or the notepad.

The unit has three buttons of its own, on port B pins 3, 6 and 7, low when pressed. They aren't on Plug's buttons.

How fast the stick moves the mouse, and how often a held key comes again, are made up.
