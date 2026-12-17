# Square-wave checks

One dance-mat board's game pulses a port pin high at start, then counts level changes on another pin.
Its timebase interrupt acknowledges by writing back the whole status register, which clears every
timebase flag, so its tick counts at 4096 Hz. It wants 25 changes while that count is between 2200 and
3199, 0.54 to 0.78 seconds, so something on the board puts out a square wave of about 16 to 23 Hz once
started. Worked out from the game's own code; MAME 0.289 patches the check out instead.

We start a wave with a 26 ms half period, the middle of what the game accepts, at each rising edge of
the starting pin. The real part and its exact rate aren't known. The boards are in `PULSES` in
`tools/mksets.py`.
