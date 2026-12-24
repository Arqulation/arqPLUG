# Touch panel (SPG2xx, SPI port)

Three TV touch games have a small pad instead of a joystick. This comes from one game's code; the chip on the pad
isn't known.

- The console is the SPI master and takes each byte in the SPI interrupt. It sends `0xF3` until the last two bytes
  it got are `0x40` and `0xC0`, then sends zeros and takes 42 bytes: 21 words, low byte first. The last word has to
  be `0xC0C0`.
- The other 20 words are how strongly each line of the grid is touched, 8 rows and 12 columns, in this order: rows
  4-7, columns 0-3, rows 0-3, columns 11-8, columns 4-7.
- A line above 24 is a touch. The game finds the strongest row and column and takes the exact place from their
  neighbours, 16 steps to a line.
- Where the finger lands is the start of a swipe. While it is more than 15 steps away along one axis and within 5
  along the other, the game sees that direction held.
- Two outer lines adding up to more than 56 on the left, the right and the top at once are a button of their own (a
  hand over the pad).
- Pressing the pad down is port C pin 11, high when pressed.

The SPI registers are as MAME has them: control `0x3D40` (bits 0-2 the clock), send status, send data, receive
status, receive data and flags. A status word's bit 14 enables its interrupt and bit 15 is its flag, cleared by
writing it back. Both go to the CPU's IRQ 3. The games leave the interrupt enables at `0x3D21` at zero and still
expect it, so those don't gate it.
