# Key chip on port A

Some sports and fitness boards have a small chip on port A pins 0-6 that reads the controllers and answers a
start-up check. Worked out from the games' own code; MAME 0.289 patches the check out instead and
doesn't model the chip.

- Pin 6 low holds it in reset. Pin 5 is its ready line: low when it will take a transfer.
- A transfer starts when pin 4 falls. Each edge of pin 4 after that moves it on.
- If pin 3 is high at the first rising edge, it's a button read: the chip puts a nibble on pins 0-3 at
  that edge and the next three. They make two bytes, low nibble first, with a pressed button low.
- If pin 3 is low there, it's a query: the game clocks out four bits on pin 3 (low bit first, each
  taken as pin 4 falls), then gives one more clock and reads the answer from pins 0-3.
- The rising edge after the last nibble or the answer raises pin 5 until the chip is ready again.

The answers to the 16 queries are the same in every game that has the chip, each of which keeps the
full table to check against: 4 d a 8 7 6 b f 2 c 5 e 3 0 1 9.

How long pin 5 stays high isn't known; we hold it for 20 µs, which the games' polling loops accept.
The first byte's bits, found by pressing each one in the games' menus: 0 right, 1 left, 2 down, 3 up,
4 a select button, 5 nothing seen yet, 6 back, 7 another select button, which we give to Start. What the
second byte carries isn't known, so it reports nothing pressed. The boards are in `KEY_CHIPS` in
`tools/mksets.py`.
