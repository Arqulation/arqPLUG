# Check chip (SPG2xx, port A)

One TV game asks a chip a question as it starts and only reads its buttons if the answer is right. This comes from the
game's code; the chip isn't known. It shares port A pins 7-14 with the buttons. Port B pin 4 selects it (low) and
port B pin 6 is its clock.

1. Pin 4 goes low, then the clock rises (after falling first, if it was high).
2. The game puts the low byte of a 16-bit number from its timer on the pins and lowers the clock, then the high byte
   and raises it.
3. It lets go of the pins, lowers the clock and reads the answer's low byte, then raises it and reads the high byte.
4. The answer has to be the number XORed with `0x9999` and rotated left by 3.

With pin 4 high again, the same pins are the buttons, low when pressed: the first player's while the clock is low and
the second's while it's high. With one player the game takes either.
