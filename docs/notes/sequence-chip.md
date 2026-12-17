# Sequence chip

The 100-in-1 and 200-in-1 handhelds check a chip on port A when they start and when a game starts or
exits. Worked out from the games' own code; MAME 0.289 patches the checks out instead.

The game drives pin 0 high, drives 7 on the data pins (1, 2 and 12-15, a 6-bit value: bits 0-1 on
pins 1-2, bits 2-5 on pins 12-15), then lets pin 0 fall. Some games drive it low themselves, others
set it as an input and wait for the chip to pull it low. Setting the pin up takes the game several
register writes, which glitch it for a few cycles; it holds the pin high for a while before a real
request, so ours counts a fall only after 2 µs high, and only with the data pins driven (other code
toggles pin 0 with them left as inputs). The game then sets the data pins as inputs and
reads the chip's next value.

Over six requests the game wants 0x15, X, 0x2A, a first key, a second key, then 0x20. It keeps X and
later checks, without a request, that the chip shows -X (six bits). Each bank holds its keys as two
ROM words: the game banks have 9 and 0x20, the menus other values. Every check also takes 9 for the
first key, and then skips the second key and wants 0x20 next.

So ours answers 0x15, 0x20, 0x2A, 9, 0x20, 0x20 and starts again, resting on 0x20 (which is -X for X
at 0x20). A menu's short check leaves it a step ahead, and the next check fails once and is retried
in step. The real chip's values, its value at power-up and how it keeps in step aren't known. The
games also look for 0x0C before the first request, but a chip that shows it sends the 200-in-1 menus
down a path that stops the board, so ours doesn't.
