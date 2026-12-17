# Square-wave checks

One dance-mat board's game pulses a port pin high at start, then counts level changes on another pin.
Its timebase interrupt acknowledges by writing back the whole status register, which clears every
timebase flag, so its tick counts at 4096 Hz. It wants 25 changes while that count is between 2200 and
3199, 0.54 to 0.78 seconds, so something on the board puts out a square wave of about 16 to 23 Hz once
started. Worked out from the game's own code; MAME 0.289 patches the check out instead.

We start a wave with a 26 ms half period, the middle of what the game accepts, at each rising edge of
the starting pin. The real part and its exact rate aren't known. The boards are in `PULSES` in
`tools/mksets.py`.

Other boards run the same kind of check, each from its own game code:

| Boards | Start | Wave | Accepted | Half period |
| --- | --- | --- | --- | --- |
| 101-in-1 arcade collection | A10 falls | A13 | 25 changes in 2001-3999 ticks of a 4096 Hz count | 26 ms |
| Guitar game | B1 falls | B3 | the same check | 26 ms |
| 250-in-1 arcade collections | A12 falls | A14, then A13 | two rate checks, one per pin | 68 ms, 127 ms |
| Dance mat with a menu | A14 rises | A13 | 6 to 8 rising edges in 3 seconds of a 1024 Hz count | 214 ms |

The 250-in-1 menu passes with these rates. MAME uses 6 Hz and 12 Hz timers there and notes the games
still fail, so they may want rates of their own.
