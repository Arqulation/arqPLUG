# A controller that sends pulses

One GPL16250 unit's bat and base talk to the console without a wire. The receiver drives external input A
(`0x78a0` bit 0), and the program flips the edge it waits for with P_MINT_Ctrl (`0x78a8`) bit 4 and counts 56 us
timer ticks between edges. All of this comes from the program; the parts aren't identified.

- The line rests high. A mark is low for 8 to 14 ticks. The space after it is 9 to 13 ticks for a 1 and 17 to 27
  for a 0. Here a mark is 600 us and the spaces are 600 and 1200.
- A packet is 13 bits, the first sent the highest: ten data bits, inverted, then how many of those ten are 0, modulo
  8. One more mark ends it.
- More than 100 ticks of quiet ends a packet. Two packets in a row have to match before they count.
- With nothing heard for 14 frames the program lets go of every bit but 5 and 6.

| Bits | Contents |
| --- | --- |
| 4 | The swing |
| 5-6 | Which sport the unit is set up for, 1 to 3. 0 shows how to set it up |
| 7, 8, 9 | The yellow, green and blue buttons |

Bits 0 to 3 do nothing seen so far. The arrows send them. The sport is only looked at once the opening pictures
are over, about half a minute in.

Here Select turns the unit to the next sport, A swings, and B, X and Y are yellow, green and blue. How often the
real unit sends isn't known: this one sends while a button is held, when something changes, and twice a second.
