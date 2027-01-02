# Speech chip

The storybook unit has a speech decoder on the SPG2xx's serial interface and port C. It plays Sunplus's own speech
formats, by the labels on one cartridge's clips. MAME 0.289 has no device there: it returns random bits on C10 and
C11 to get past the start. This is worked out from the cartridges' own code and clips.

**Transfers.** The program puts a control word in `0x3D52`, starts the interface by writing `0x14E0` to
`0x3D50`, then writes 15 words to `0x3D54`. Control bit 14 says the word holds a command, bit 13 that the 15
words are filler. The commands seen:

| Low 13 bits | Use |
|---|---|
| `0x0800` + 0 to 15 | volume |
| `0x1003` | play a clip |
| `0x1002` | play a clip in the band coding |
| `0x1800` + 10 bits | the clock's divider |
| 32 | stop |
| 17, 18, 21 | sent around the clock's setup and after a stop |

**Status.** The program takes both pins off their special function, toggles C11 a few times, makes it an input,
then clocks 16 bits in on C12, high bit first. It uses the low byte:

| Bit | Meaning |
|---|---|
| 0 | the clip has finished |
| 2 | ready for the next clip's address |
| 4 | playing |
| 6 | wants 15 more words |

**Clock.** At start the program waits for a zero status, then steps the divider down from 499 or 999
until half a period of the square wave on C10 takes 65 passes of its loop or fewer, or 98 on one cartridge. It uses
that divider from then on, which sets the rate clips play at. The loop asks for two wait states, and with them 65
passes are 12.0 kHz and 98 are 8.0. Wait states aren't emulated, so the wave here is faster by the same amount.

**Clips.** A clip opens with its length in bytes (32 bits), counted after the length itself. 18-byte frames
follow. Every clip in the cartridge checked is a whole number of them, and one short clip is the same frame four
times over.

**Frames.** The coding is close to FS1016, the US government's 4.8 kbit/s speech standard (CELP), with
144 bits for 160 samples. They play at 12 kHz, 13.3 ms a frame, where the standard has 8 kHz. Fields are packed low
bit first, through the bytes in order.

| Bits | Field |
|---|---|
| 34 | ten line spectrum values of 3, 4, 4, 4, 4, 3, 3, 3, 3 and 3 bits, in FS1016's tables |
| 4 | always 2, after the second value's lowest bit |
| 4 x 8 or 5 | each part's pitch: 8 bits in the first and third, 5 around the one before in the others |
| 4 x 9 | two pulses, numbered as a pair out of 30 places on even samples; only the first 20 fit this rate |
| 4 x 5 | pitch gain |
| 4 x 4 | pulse gain |
| 4 x 2 | the pulses' signs, the later pulse's first |

The pitch is laid out as in G.729 (section 3.7), with shorter periods. An index i alone is (i + 40) / 3 samples below
192 and i - 115 from there. The 5-bit ones go by thirds of a sample from 5 whole samples under the period before.

Evidence, from the 57,946 frames of one cartridge:
- With FS1016's tables the spectrum values rise in every frame. Shuffled between frames, 8 to 20% don't.
- The pair numbers used are exactly those of 20 places in a table for 30.
- The pulses should land where the repeated wave is strong. Two separate sets of clips both put that at its best with
  the same pitch table, the one above. With it, the pulses' signs agree with the wave's over twice as well in the order
  given as the other way round.
- The stories highlight each word at a time in milliseconds, and across four cartridges the last word's time grows by
  12.5 to 13.2 a frame with the clip's length, near the 13.3 that the divider gives.

Guesses: pitch gain is even steps up to 1.1 (the clips' peaks agree best there, and at 1.2 some run away), pulse gain is
FS1016's table without its signs, the pulses are on even samples rather than odd, the overall level, volume being even
steps, 128 bytes held in the chip, and half a period of the wave being four CPU cycles for each step of the divider.
Nothing was compared with a real unit's sound.

The real chip's output filter isn't known. `smooth` is the usual one for this coding, chosen by ear, and a player can turn
it off (Smooth Speech).

**The band coding.** Command `0x1002`'s clips. After the length comes a word, `0x8008` for frames of 40 bytes or
`0x8007` for 32, then the frames, and the last one has four bytes before it, `ff ff 80 01`. A frame is 128 samples,
10.7 ms at 12 kHz. Fields are packed low bit first here too. One cartridge has kept its clips' 48-byte labels: `SUNPLUS
SPEECH`, then among others the rate, 12000, and the bits a second, 16000 for `0x8007` and 20000 for `0x8008` (they're
counted at 8 kHz).

A frame opens with the loudness of 16 bands, 4 bits each, low bands first. The bands' values follow in the same order, and
a band has eight. How many bits it gets depends on where its loudness ranks in the frame, with the lower band first
when two are level:

| Rank, of 40 bytes | Of 32 | Bits | Values sent |
|---|---|---|---|
| 1 to 5 | 1 to 3 | 32 | all eight, in 3 bits |
| 6 | 4 and 5 | 24 | all eight: four around the peak (from the one before it) in 3 bits, the rest in 1 |
| 7 | none | 16 | seven, in 1 bit: the last is left out when the peak is in the first half, or else the first |
| 8 to 12 | 6 | 8 | the peak and its two neighbours, in 1 bit |
| 13 to 16 | 7 to 16 | 4 | the peak |

Each band's bits are the peak's place (3 bits), then for each value sent its sign and its size against the peak. The peak
itself has only a sign.

The values are an MDCT's: 128 of them over 256 samples, with a sine window and the halves overlapped.

Evidence:
- The bits add up to 256 for every frame, or 192, and in silent frames every band reads as the same zeros.
- Read this way, the sign bits are set 50.2 to 50.3% of the time in every part of the frame. Ranking ties the other way,
  or putting the bands in order of rank, gives 52% and more.
- Voiced sound repeats best with the plain MDCT. With the values or the window turned around it repeats much less.

Guesses: a step of loudness is 4.3 dB, and the sizes are 0.04, 0.11, 0.18, 0.27, 0.36, 0.45, 0.58 and 0.79 of the peak, or
0.1 and 0.5 in 1 bit. Both come from comparing how the values spread with the other coding's voice. The level is set to
match that voice too.

**The unit's controls.** All are on the SPG2xx's ports, and MAME 0.289 has the buttons only. The wheel is two switches on
A13 and A14, a quarter of a turn apart, and the program counts a click for every four steps. It counts once the player
has chosen to read alone (the yellow button, after the story's own choice), and each click moves one word on or back. The
Read To Me button says the word then, and does nothing on a page that's read out. C2
is a slide switch, high at rest. When it moves, the program asks whether to go on with the TV or without, and without it
the picture stays white. A hidden test screen shows the wheel's count.

**The way out.** The voice's 12 kHz goes to the SPG2xx's 70 kHz through a 16-sample windowed sinc. Holding each sample
instead put tones above 6 kHz that the clips can't hold, and the voice sounded harsh over the music.
