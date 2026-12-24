# Voice chip (SPG2xx, UART)

One talking toy listens for words through a chip on the UART. This comes from the game's code; the chip isn't known.

- The game picks one of 27 word lists, each with up to six words, and waits for one of them.
- Commands from the game, with the chip's answer:

| Command | Then | Answer |
|---|---|---|
| `60` or `B0`: listen | list number | `90`, and later the word heard |
| `80` | 2 bytes | `90` |
| `A0`: set the clock | 3 bytes, BCD | `90` |
| `50`: read it back | | `A0` and 4 bytes |
| `00` | | `70` and 3 bytes |
| `D0` | | `E0`, `E2` or `E4` |
| `E0`: stop listening | | none expected |
| `F0`, `30`, `20`-`24` | | `90` |

- A word is `C0` plus its place in the list. `CF` is a word it didn't make out, and `80` in place of `90` makes the
  game send the command again.
- A received byte sets bit 0 of `0x3D31` and bit 8 of `0x3D22`, which goes to IRQ 3. Writing the bit back clears it.

arqPLUG says the words with buttons: A, B, X, Y, L and R are the list's first to sixth word. The clock and the
two unnamed answers (`70`, `E0`) are made up: zeros, which the game accepts.
