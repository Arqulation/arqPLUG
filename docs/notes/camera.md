# Camera (SPG2xx)

One music game watches the player with a camera on the video chip's capture input. This comes from the game's code.

- The camera's settings go over the I2C block (`0x3D58`-`0x3D5E`).
- The chip compares each picture with the last. `0x289D` turns that on (bit 0) and sets how much change counts (bits
  1-7). `0x2895` is where in RAM the result goes.
- The result is 40x30 cells of 8x8 pixels, two to a word: bit 1 is the left cell and bit 0 the right one. A set bit
  means something moved there.
- The game looks for movement in the cells under each thing on screen.
- Camera registers `0x7E`-`0x80` are how bright the picture is. A hand held over the lens makes it dark; two seconds
  of that with little movement is the game's way of going back.

arqPLUG has no camera picture. The stick, or a touch on the screen, moves a hand that marks the cells around it, and
Start covers the lens.
