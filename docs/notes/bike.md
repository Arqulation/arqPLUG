# The exercise bike

An SPG2xx unit whose programs are all on cartridges. MAME 0.289 has its buttons and feeds the rest with random
values; this comes from the cartridges' own input code.

**The handlebar** closes one of five contacts to ground, port A pins 0 to 4 from left to right, or two neighbours when
it's between them. That gives nine places. The programs turn the five pins into -4 to 4 with a table, which has nothing
for any other mix.

**The pedals** pass two sensors in each turn. Each pulls its own pin low, port A pin 5 or 6, and port C pin 0 with it, and
raises the external interrupt (`0x3d22` bit 9). Most handlers look at C0 first and leave if it's high. The others
only read pin 5.

**The handlebar's cable.** One cartridge looks for it as it starts. It pulls port B pin 6 down and up, and measures it
on ADC channel 2. A pin that stays low and reads under `0xe00` is a cable in place; one that reads more gets a picture of
the bike with its cable out, for good. A pin that only follows the pull is let through too.

**Direction.** The program times the pulses. The sensor on pin 6 coming less than half a turn after the one on pin 5 is
pedalling forward, and more than half is backward. Here it's a quarter of a turn one way or the other.

**Power.** Port B pin 5 holds the bike's power on. Every program raises it while it runs and lets it fall to switch off,
which is what the stop sign in a ride's menu does. Some write the chip's sleep code too (`0xaa55` to `0x3d28`, which only
counts with `0x3d20` bit 14 set: they also write it as they start, without that bit). Here the picture goes black, and any
button starts the program again.
