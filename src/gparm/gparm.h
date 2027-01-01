/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "../i2cmem.h"
#include "../spg2xx/spg2xx.h"
#include "nandecc.h"
#include "sdcard.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// GeneralPlus's ARM TV game chips (MAME's generalplus_gpl32612.cpp and kin): an ARM926EJ-S, SDRAM at
// 0, internal RAM at 0xF8000000, peripherals at 0xC0000000 and 0xD0000000, booting from an SPI flash
// or a NAND flash through a boot ROM inside the chip (not dumped), which this machine stands in for.

struct GpArmCpu {
	uint32_t r[16], cpsr, spsr;
	uint32_t bank[6][7];
	uint32_t bankSpsr[6];
	uint32_t prefetch[2];
	uint32_t mode;
	bool irqMasked;
	bool fetchSeq;
	bool halted;
};

// What the Cortex-M4 has besides (cortexm.inc): exceptions by number, the board's interrupts from 16
enum { CM_LINES = 256 };
struct GpArmCortex {
	uint32_t vectors, control, otherSp, grouping;
	uint32_t enabled[CM_LINES / 32], pending[CM_LINES / 32], activeBits[CM_LINES / 32], lines[CM_LINES / 32];
	uint8_t priority[CM_LINES];
	uint32_t tickPart;             // of a beat of the crystal
	uint32_t sources;              // the board's lines as last passed on
	uint64_t clock;                // its clock: a count of 32768 a second
	uint8_t clockReg[256];
	uint16_t radio[128];           // the radio chip's registers
	struct I2cMem tv;              // what the TV says of itself
	uint8_t radioCmd, radioCount;  // the transfer's first byte and how many have passed
	uint8_t padPacket[14];         // what the pad sent last, with its length first, and how far it's been read
	uint8_t padRead, padSent;      // (and how many it has sent)
	uint32_t padFrom;              // when the radio began to listen
	bool padKnown, padCalled;      // the console has answered it, and has read its call
	uint32_t fp[32], fpStatus, fpContext, fpAccess;
	uint32_t active, tickControl, tickReload, tick;
	uint16_t exception;
	uint8_t it, ge, basepri;
	bool fpUsed;                   // since the last exception: its registers are part of what is kept
	bool primask, faultmask, process, exclusive, look, tuning;
};

enum { GPARM_SDRAM = 32 << 20, GPARM_IRAM = 64 << 10, GPARM_LINE_MAX = 1024 };
#define GPARM_IN_SDRAM(a) (!((a) >> 28 & ~2u))   // from 0 and again from 0x20000000
enum { GPARM_NAND_BLOCKS = 8192, GPARM_NAND_STRIDE = 4096 + 256, GPARM_NAND_POOL = 64 };

// The motion sensor (sensor.c): the bus's lines, where the transfer stands, and the registers written
enum { SENSOR_IDLE, SENSOR_ADDRESS, SENSOR_INDEX, SENSOR_WRITE, SENSOR_READ };
// The laptops' mouse sensor (mouse.c)
struct GpArmMouse {
	int32_t moved[2];              // since the last read, in 256ths
	uint32_t idle;                 // no pulse yet this frame
	uint32_t bits;                 // of the transfer, 0 to 15
	uint8_t command, shift, regs[8];
	bool clock, out;
};

// The laptops' pin expander (keypins.c)
// The touch panel's controller (touch.c)
struct GpArmTouch {
	bool down;                        // touched, as of the last frame
	bool clock, level, low, active;   // the bus's lines as the program has them, the data pulled low here, addressed
	uint8_t phase, bits, shift, address, reg, at;
	uint8_t data[12];                 // the last reading
};

struct GpArmKeyPins {
	uint8_t regs[16];
	uint8_t command, shift;
	uint32_t bits, idle;           // of the transfer, and the frames since its last clock
	bool clock, out;
	bool motion;                   // the transfer is the motion sensor's
};

struct GpArmSensor {
	bool data, clock;              // the lines as the program drives them
	bool out;                      // what the sensor lets the data line be (false: held low)
	uint8_t phase, next, bits, shift, index, device;
	uint8_t reg[2][128];
};

// A display panel with its own memory (panel.c): its command, the window, the pixel being written, and
// the part of the memory shown
#define GPARM_PANEL 320
struct GpArmPanel {
	uint8_t command, format, args[4];
	uint32_t count, sent;
	uint16_t x0, x1, y0, y1, x, y;
	uint16_t shownX, shownY, shownW, shownH;
	uint16_t pixels[GPARM_PANEL * GPARM_PANEL];   // RGB565
};

// The JPEG decoder and the scaler (jpeg.c): the decoder's place in its data, the unit it's on, the data given and what's
// kept of the piece before, and each one's time left and the interrupt it then raises
struct GpArmJpegPlace {
	uint32_t at, held, bits;
	int16_t dc[3];
};
struct GpArmJpeg {
	struct GpArmJpegPlace place;
	bool running;
	uint32_t unit, from, length, total, kept, busy, raise;
	uint8_t keep[4096];
	uint32_t row, lines, scaling, scaled;   // the scaler's next output row and the input lines it's been given
};

struct GpArmState {
	struct GpArmCpu cpu;
	struct GpArmCortex cm;
	uint32_t control;     // CP15 register 1
	uint32_t ttb, dac;    // CP15 registers 2 and 3
	uint8_t iram[GPARM_IRAM];
	uint32_t regAddr[4096], regValue[4096];   // peripheral registers as written, by address (open hashing)
	uint32_t cs;                     // the GPIO register whose bit 1 selects the SPI flash (low)
	// The SPI flash: its command, the bytes of it seen, and its address
	uint8_t spiCmd;
	uint32_t spiCount, spiAddr;
	bool spiWel;                   // the flash's write enable latch
	uint8_t spiFifo[8], spiFill;   // the port's receive FIFO, for a program that moves bytes itself
	uint8_t tiltFifo[8], tiltFill, tiltCmd, tiltReg[32]; // and the second port's, with the motion sensor on it: its command and registers
	bool tiltData;                 // the command is in
	// The interrupt controller at D0100000: source n (1-32) is bit 32-n of the lines and of the mask
	uint32_t irqLines, irqMask;
	bool irqOff;                   // +0x38 bit 0
	// The timers at C0020000, 0x20 apart (A to F; E paces the DAC): control, preload, count, and the
	// part of a tick under way
	uint32_t timerControl[6], timerCount[6], timerPart[6];
	uint16_t timerPreload[6];
	uint32_t timerOverflows[6];    // overflows so far (the DAC's clock counts timer E's)
	// The DMA unit's channels as they run: where each is, how much is left, and the next buffer a
	// double-buffered one has been given
	uint32_t dmaSrc[8], dmaDst[8], dmaLeft[8], dmaNextSrc[8], dmaNextCount[8];
	uint8_t dmaBusy, dmaNext;      // a bit a channel
	// The DAC at C00D0000: two channels (A left, B right), each a FIFO of 16 samples taken at half
	// timer E's rate, alternately
	int16_t dacFifo[2][16];
	uint8_t dacFill[2];
	int16_t dacOut[2];             // what each channel puts out now
	bool dacStereo;                // channel B on: the right side its own
	uint32_t dacTicks;             // timer E's overflows already served
	uint32_t soundPart;            // bus cycles towards the next output sample
	// The ADC's manual conversions (C00C0004): its control and the value converted
	uint32_t adcCtrl, adcData;
	// The NAND controller and its chip: the last command, the page and column read from, what the data
	// register gives (1 the ID, 2 the page, 3 the status)
	uint32_t nandRow, nandCol;
	uint8_t nandCmd, nandMode;
	// The chip's blocks erased or written since, kept apart from the dump: for each block 0 as dumped, 255
	// erased, else its place in the pool plus 1; and the page being filled for a program command
	uint8_t nandSlot[GPARM_NAND_BLOCKS], nandSlots;   // (the last isn't used now)
	bool nandFailed;
	uint8_t nandBuffer[GPARM_NAND_STRIDE];
	struct SpgSound sound;         // the sound unit at D0400000 (sound.c)
	// The interrupt controller's FIQs: source n (1-4) is bit 4-n of the lines and of the mask (+0x34)
	uint32_t fiqLines, fiqMask;
	// The display controller at D0500000: interrupts let through (+0x188) and raised (+0x18C)
	uint32_t tvIrqOn, tvIrq;
	uint32_t ppuBusy;              // bus cycles till the picture unit's frame (started at +0x1F0) is done
	uint32_t dmaIrqOn;             // the DMA channels that interrupt when done
	uint32_t line;                 // the line the display is on
	char uart[128];                // the debug port's line so far
	uint32_t uartFill;
	// The picture unit at D0500000: its registers (to +0xFFF), palettes (+0x1000), sprites (+0x2000) and
	// the sprites' extra words (+0x6000), a 32-bit word each
	uint32_t ppu[0x2000];
	struct GpArmSensor sensor;
	struct GpArmMouse mouse;
	struct GpArmKeyPins keyPins;
	struct GpArmTouch touch;
	struct I2cMem eeprom;            // the NAND boards' settings chip, on port C
	struct I2cMem clock;             // some boards' clock chip, on the same two pins
	uint32_t clockPart;              // 2048ths into its second
	uint8_t dayReg[16];              // the other clock inside, on its own supply: seconds, minutes, hours, days (two), and from 8 on control, status and what may interrupt
	uint16_t dayPart;                // 2048ths into its second
	struct I2cMem camera;            // the camera's registers, on the same two pins (camera.c)
	uint32_t cameraPart;             // the screen's frames since it was switched on
	struct GpArmPanel panel;
	struct GpArmJpeg jpeg;
	uint32_t rtcStatus, rtcPart, rtcBeats;   // the real-time clock's interrupts raised, and its 2048 Hz beat
	uint32_t lockStep;             // the questions the lock chip has been asked
	bool powerHeld, powerCut;      // the program holds its own power on, and has let it go
	uint32_t powerKey;             // the frames the power key that switched the unit on is still held
};

// The bytes each row of the picture was made from, and how: a row whose bytes are still the same is left as it is
struct GpArmShown {
	uint32_t const* picture;       // the picture it's about, NULL if what's there is something else
	uint32_t enable, fade;
	unsigned w, h;
	bool ppu;
	uint8_t rows[480][2 * GPARM_LINE_MAX];
};

// A sprite as the registers have it, for one picture (video.c)
struct GpArmSprite {
	uint32_t at;                   // its pixels
	unsigned n, w, h, bpp, bytesPerRow, attr, base, level, format;
	unsigned turn, zoom;           // zoom 0: neither
	int x, y, top;
	unsigned rows;                 // the lines from top it can be on, 0x400 for any
	bool tilted;                   // a 2.5D one
};

// Pages of memory as last used, by address: [privileged][writing]
enum { GPARM_JIT_PAGES = 512 };
struct GpArmPage {
	uint64_t tag;
	uint8_t* host;
};
struct GpArmPages {
	struct GpArmPage page[2][2][GPARM_JIT_PAGES];
};

struct GpArm {
	// As the Cortex-M4 runs: the instructions left till the next thing to happen, those since the clocks were last moved on with
	// them, and the frame's part they are in (of 32); and where compiled code left to the interpreter. (First, where compiled code
	// can reach them)
	int32_t left, ahead;
	bool caughtUp;                 // the clocks were, in the instruction that ran last
	unsigned slice;
	uintptr_t jitSite;
	struct GpArmPages* pages;      // the ARM926's compiled code finds memory by
	uint8_t* ram;                  // the SDRAM, to the ARM926's recompiler
	struct GpArmJit* jit;          // the ARM926's recompiler, NULL without one
	struct GpArmState s;
	bool cortex;                   // a Cortex-M4, in place of the ARM926
	uint8_t* sdram;
	uint8_t* codePages;            // the pages of it with compiled code from them
	uint8_t* spi;                  // the SPI flash, a copy the program can write
	uint32_t spiSize;
	const uint8_t* nand;
	uint32_t nandSize;
	bool oldNand;                  // it starts with the older boot header
	uint8_t* flash;                // the unit's save: the SPI flash, the pool, and which block is where in it
	size_t flashSize;
	uint8_t* nandPool;             // the written blocks, GPARM_NAND_POOL of them
	uint32_t nandPoolSize;
	struct NandEcc* ecc;           // the pages' error correction, on the boards that use this code
	uint32_t eccRow;               // the page last corrected, in eccPage (~0: none)
	uint8_t eccPage[GPARM_NAND_STRIDE];
	unsigned nandPage, nandSpare;   // the data and spare bytes of a page, from the dump's size
	uint16_t buttons;
	uint64_t typed;                // its keyboard's keys (enum PlugKey), and where they are in the grid
	const struct PlugTyping* typing;
	uint32_t* turned;              // the picture before it's turned upright, NULL for the units it needn't be
	struct SdCard* card;           // the SD card, NULL without one
	const struct PlugPins* pins;   // the keys, NULL when they aren't known
	const struct PlugPen* pen;     // the touch panel, NULL without one
	uint16_t touched[2];           // where the stick points, as the touch panel's controller measures it
	bool penDown;                  // as of the last frame
	int16_t tilt[2];               // the stick while the pen is up, for the units with a motion sensor on the expander's bus
	uint8_t cell[2];               // the touch cell A presses, across and down, on the units that have a grid of them
	bool turnLeft;                 // the upright picture's quarter turn is to the left
	bool lockChip;                 // a lock chip on ports C, F and G
	bool framePulse;               // the panel tells of each frame on the first interrupt pin
	bool handheld;                 // a pocket unit with four keys on port D (its flash has the GPNV header)
	uint32_t busData, busClock;    // port C's pins for the settings and clock chips' bus
	bool camera;                   // it has a camera
	bool cameraBeside;             // on lines of its own, not the settings chip's
	bool flashRecalled;            // the written blocks' places are in, from the save the frontend may have put back
	bool clockChip;                // it has a clock chip, and no 32768 Hz crystal for the clock inside
	bool debug;
	uint32_t warned;               // debug notes already given
	uint64_t steps;
	uint32_t frames;               // frames run (for the debug dump)
	unsigned width, height;        // the picture's size
	uint16_t adc[8];               // what each ADC channel reads (keys on a resistor ladder)
	int16_t* sound;                // the frame's sound, as it is made
	size_t soundFrames, soundMax;
	unsigned lineWidth, lineHeight;   // the size the picture unit draws at
	uint16_t line[GPARM_LINE_MAX];    // a line as the picture unit draws it, RGB555 (bit 15 clear)
	struct GpArmSprite sprites[4][512];   // by depth, for the picture being drawn
	unsigned spriteCount[4];
	uint64_t spritesOn[4][1024][8];   // and which of them each line has, a bit each
	uint16_t colours[2048];           // the palette as that picture has it
	uint8_t* code;                 // where the later chip's program was last fetched from, and its page (addresses' upper 20 bits)
	uint32_t codePage;
	struct CmJit* cmJit;            // the Cortex-M4's recompiler, NULL without one
	struct GpArmShown* shown;      // what the picture was last made from
	uint8_t* codeLines;            // for each 256 bytes of memory (SDRAM, then the chip's own) whether there is compiled code from it
};
enum { GPARM_CODE_LINES = (GPARM_SDRAM + GPARM_IRAM) >> 8 };

bool gpArmInit(struct GpArm* m, const uint8_t* spi, uint32_t spiSize, const uint8_t* nand, uint32_t nandSize, bool clockChip, bool busTurned,
               bool card, bool onItsSide, bool turnLeft, bool cell, bool lockChip, bool framePulse, bool camera, const struct PlugPen* pen, const struct PlugPins* pins);
void gpArmFree(struct GpArm* m);
void gpArmReset(struct GpArm* m);
void gpArmButtons(struct GpArm* m, uint16_t buttons, const int16_t stick[2]);
size_t gpArmRunFrame(struct GpArm* m, uint32_t* picture, int16_t* sound, size_t max);
void gpArmLoading(struct GpArm* m, const uint8_t* sdram);   // a state's SDRAM is about to take the place of this one's
void gpArmLoaded(struct GpArm* m);
// The memory at an address, NULL for what isn't, and its place in codeLines (in bytes)
uint8_t* gpArmMemory(struct GpArm* m, uint32_t a);
static inline uint32_t gpArmPlace(const struct GpArm* m, const uint8_t* p) {
	return (size_t) (p - m->sdram) < GPARM_SDRAM ? (uint32_t) (p - m->sdram) : GPARM_SDRAM + (uint32_t) (p - m->s.iram);
}
// Bytes of SDRAM were written, by something other than the CPU
void gpArmWrote(struct GpArm* m, uint32_t a, uint32_t size);

// sound.c
uint32_t gpArmSoundGet(struct GpArm* m, uint32_t o);
void gpArmSoundPut(struct GpArm* m, uint32_t o, uint32_t v);
void gpArmSoundSample(struct GpArm* m);
bool gpArmSoundBeat(struct GpArm* m);
bool gpArmSoundFiq(struct GpArm* m);
void gpArmSoundReset(struct GpArm* m);
void gpArmSoundLoaded(struct GpArm* m);

// gparm.c, for the units: a peripheral register as stored, and an interrupt source's line
uint32_t* gpArmReg(struct GpArm* m, uint32_t a);
void gpArmIrq(struct GpArm* m, unsigned source, bool on);

// camera.c
void gpArmCameraReset(struct GpArm* m);
void gpArmCameraLines(struct GpArm* m, bool scl, bool sda);
bool gpArmCameraFrame(struct GpArm* m);

// jpeg.c
uint32_t gpArmJpegSize(struct GpArm* m, bool height);
void gpArmJpegWrite(struct GpArm* m, uint32_t a, uint32_t v, uint32_t was);
void gpArmJpegRun(struct GpArm* m, uint32_t cycles);

// keypins.c
bool gpArmKeyPinsPicked(struct GpArm* m);
uint8_t gpArmKeyPinsByte(struct GpArm* m, uint8_t out);
void gpArmKeyPinsLines(struct GpArm* m);
void gpArmTouchLines(struct GpArm* m, bool clock, bool data);
void gpArmTouchFrame(struct GpArm* m);
void gpArmPinIrqUpdate(struct GpArm* m);
uint32_t gpArmTouchRead(const struct GpArm* m, unsigned port, uint32_t v);
uint32_t gpArmKeyPinsRead(const struct GpArm* m, unsigned port, uint32_t v, uint32_t in);
// mouse.c
void gpArmMousePins(struct GpArm* m);
uint32_t gpArmMouseRead(const struct GpArm* m, unsigned port, uint32_t v, uint32_t in);
uint32_t gpArmPortOut(struct GpArm* m, unsigned port);   // a port's output register
void gpArmMouseMove(struct GpArm* m, const int16_t stick[2]);

// sensor.c
void gpArmSensorReset(struct GpArm* m);
void gpArmSensorPins(struct GpArm* m, uint32_t level, uint32_t outputs);

// panel.c
void gpArmPanelControl(struct GpArm* m, uint32_t v);
void gpArmPanelStream(struct GpArm* m);
bool gpArmPanelShown(const struct GpArm* m);

// video.c
void gpArmPpuSize(const struct GpArm* m, unsigned* w, unsigned* h);
void gpArmPpuDraw(struct GpArm* m);
uint16_t gpArmSpriteWords(const struct GpArm* m, unsigned word);
void gpArmPicture(struct GpArm* m, uint32_t* picture);
