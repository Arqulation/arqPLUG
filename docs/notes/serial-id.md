# V-Tac serial ID chips

Some V-Tac boards carry a small writable serial chip on a port's pins 0-3. At start the game reads 32
bytes from it and compares them with a table in its ROM: the maker's name, a part code, then 1 and 0. If
they don't match, it writes the table into the chip and reads it again, and stops only if that fails
too. Worked out from the games' own code; MAME 0.289 patches the check out instead.

- Pin 2 selects the chip, and selecting it starts it at its first bit.
- Reading, each rising edge of pin 1 puts the next bit on pin 0, the high bit of each byte first.
- Writing, with pin 3 high, the first rising edge after selecting starts it and each one after takes
  pin 0's bit.

Our chip starts blank, so the game programs it on the first run. It keeps its contents across resets
but not between runs. The sets and their ports are in `SERIAL_IDS` in `tools/mksets.py`.
