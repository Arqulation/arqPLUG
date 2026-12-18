# Poker controllers

The six-player poker boards take up to six handheld controllers, each with an LCD and its own MCU.
Worked out from the games' own code; MAME 0.289 gets past them with patches at fixed addresses.

Port B pins 0-5 say which controllers are plugged in. Each controller has a select pin on port A 8-13
and a line back on port A 0-5, and they all share the UART, which runs at 0x3d30-0x3d36 (status 0x3d31:
bit 6 ready to send, bit 7 a byte in; 0x3d35 sends, 0x3d36 reads and clears bit 7).

To send a byte the game checks the controller's line is low, selects it, waits for the line to rise,
sends, deselects and waits for the line to fall. To read one it checks the line is high, selects it,
waits for the line to fall and for a byte on the UART, then deselects. A read with the line low gives
nothing, which the game takes as no news.

At start the game sends 0x3a to each controller plugged in and expects 0x3a back; that's how it finds
them. The other bytes it sends set the LCD (cards, options, the cursor) and the LED (0x38 off, 0x39 on).
A controller reports its buttons as 0x78 with bit 0 for Select and bit 1 for OK, held from the press
until it's sent.

Ours has one controller plugged in. Its reply is ready 100 µs after the byte that asked for it; how long
the real MCU takes isn't known.

The game waits for the first controller's flag in RAM before it has written it, and its start-up code
never clears RAM, so the real board relies on RAM powering up non-zero. MAME clears RAM and writes the
flag by hand; ours fills these boards' RAM with 0xFFFF at power-on.
