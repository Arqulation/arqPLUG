# GeneralPlus ARM units

The later handhelds and toy laptops run on a GeneralPlus chip with an ARM core. These facts come from the sets' own
code and from the register names in GeneralPlus's published driver headers. Each part's source file says more.

## Picture unit (`0xD0500000`, `video.c`)

- It's the GPL16250's, with a 32-bit word a register: four tile layers and sprites, drawn into a frame buffer at
  `+0x1E8` and shown from the one at `+0x1E0`.
- A layer's format is its own colour mode's. Mode 3 is YUYV whatever the final picture is.
- 16-bit layers in colour mode 1 are RGB565 with a table of rows, whatever their palette number. Mode 2 with palette
  number 5 is 32-bit.
- Sprites in the last colour mode take their format from the palette number: 1 is RGB555, 5 is 32-bit ARGB, 7 is YUYV
  and 11 is ARGB4444.
- Sprites turn in 64ths of a full turn and zoom in 32nds.
- YUYV pairs are in memory as V, Y0, U, Y1 in pixel order 3 and scaler format 4.

## JPEG unit (`0xD0700000`, interrupt 23, `jpeg.c`)

- The program reads and writes the file's header itself. The unit does only the scan, with tables the program loads.
- `+0x23C0` is the control: bit 0 compresses, bit 1 decompresses, bits 4-9 are the sampling, bit 12 is YCbCr, bit 13
  makes one YUYV picture for the scaler at the Y address, and bit 14 compresses from YUYV.
- With bit 13 set, the U and V addresses are left at 0. Writing planes then would go over the program.
- `+0x23E4` holds the interrupts: bit 0 compressed, bit 1 decompressed, bit 2 line FIFO full, bit 3 input used up.
- `+0x23F4` is how many bytes compressing made. The program's file writer takes that many, end marker included.
  Whether the real unit writes the marker itself isn't known.
- The sizes read back at `+0x12D8` and `+0x12E0` are rounded up to whole coding units.

## Scaler (`0xD0600000`, interrupt 22, `jpeg.c`)

- Bits 0-3 of the control are the format in, bits 4-7 the format out.
- Formats 6 and 7 cut a YUYV picture into cells 32 or 64 lines high, for sprites. Bits 20-21 (in) and 18-19 (out) are
  the cells' width: 0 is as wide as high, 1 is 8 and 2 is 16.

## Camera (`0xD0500240`, `camera.c`)

- The sensor is an OmniVision OV2643 at `0x60` on the I2C bus on port C, data on pin 1 and the clock on pin 2.
- Control bit 0 turns the interface on. `+0x278` is the buffer, `+0x284` the width and `+0x288` the height.
- Bit 6 of the picture unit's interrupts comes with each frame.

## Not done

- A real camera picture: a grey one stands in.
- Progressive JPEG files, and the JPEG unit and scaler running linked.
- The scaler's output FIFO and its RGB1555 output with a transparent colour.
- The camera interface's cut region, blue screen and motion detection.
- Saves of their own: progress is kept only in save states.
