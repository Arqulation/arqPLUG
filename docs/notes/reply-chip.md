# Reply chip

Two V-Tac computer-style boards check a chip on port C at start and now and then while running. Worked
out from the games' own code; MAME 0.289 patches the check out instead.

The game sends 16-bit words and reads a 16-bit reply at the same time, low bit first both ways. For each
bit it puts its bit on C8, takes C7 low, reads the chip's bit on C9 and takes C7 high again. A change on
C10 starts a word. The game reads C12 first, and with it low uses C2-C5 for the same lines; these boards
rest it high.

The reply during one word answers the word before it. The game checks only the top six bits of the
reply's high byte, which must be ((w & 0xFF) + 0x49) XOR (w >> 8) for the earlier word w. At start it
sends 0 seventeen times without checking, then a random word every so often, and it stops for good if a
reply is wrong. Ours answers with that byte and zero below it; the real chip's other bits aren't known.
