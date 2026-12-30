// The cameras some GeneralPlus ARM handhelds carry: an OmniVision OV2643 whose registers sit at 60 on the I2C bus the
// settings chip is on (ID 26 43 at 0A), or a GalaxyCore GC6153 at 80 on two lines of its own, the data on port G bit 15
// and the clock on port H bit 6 (ID 61 at F0); and the chip's camera interface at D0500240, which puts each frame in memory at
// +0x278, +0x284 pixels wide and +0x288 high, and raises bit 6 of the display controller's interrupts.
// Nothing is in front of it yet: a plain grey picture, lighter towards the top. Not done: the interface's cut region,
// cells, blue screen and motion detection.

#include "gparm.h"

#include <string.h>

#define CAMERA_DEVICE 0x60
#define CAMERA_BESIDE 0x80

static uint32_t reg(const struct GpArm* m, unsigned off) {
	return m->s.ppu[off / 4];
}

static void cameraFixed(const struct GpArm* m, struct I2cMem* c) {   // what the program can't write
	if (m->cameraBeside) {
		c->data[0xF0] = 0x61;
		return;
	}
	c->data[0x0A] = 0x26;
	c->data[0x0B] = 0x43;
	c->data[0x12] &= 0x7F;   // a reset, done at once
}

void gpArmCameraReset(struct GpArm* m) {
	i2cMemReset(&m->s.camera, 256);
	memset(m->s.camera.data, 0, sizeof m->s.camera.data);
	cameraFixed(m, &m->s.camera);
}

void gpArmCameraLines(struct GpArm* m, bool scl, bool sda) {
	i2cChipLines(&m->s.camera, m->cameraBeside ? CAMERA_BESIDE : CAMERA_DEVICE, scl, sda);
	cameraFixed(m, &m->s.camera);
}

// A frame, once every two of the screen's (30 a second): true when one has been put in memory
bool gpArmCameraFrame(struct GpArm* m) {
	uint32_t const control = reg(m, 0x240), output = reg(m, 0x244), to = reg(m, 0x278);
	uint32_t const width = reg(m, 0x284) & 0xFFE, height = reg(m, 0x288) & 0xFFF;
	if (!(control & 1) || !width || !height || (++m->s.cameraPart & 1)) return false;
	if (to >= 0x10000000) return true;
	uint8_t const uv = output & 0x40 ? 0 : 0x80;   // signed or not
	for (uint32_t y = 0; y < height; y++) {
		uint8_t const luma = (uint8_t) (200 - 120 * y / height);
		uint8_t pair[4];
		if (control & 0x40) {   // YUYV, named from a word's top byte down, or UYVY
			bool const yuyv = control & 0x2000;
			pair[0] = pair[2] = yuyv ? uv : luma;
			pair[1] = pair[3] = yuyv ? luma : uv;
		} else {
			unsigned const g = luma >> 3;
			unsigned const rgb = output & 0x10 ? g << 10 | g << 5 | g : g << 11 | (luma >> 2u) << 5 | g;
			pair[0] = pair[2] = (uint8_t) rgb;
			pair[1] = pair[3] = (uint8_t) (rgb >> 8);
		}
		gpArmWrote(m, to + y * width * 2, width * 2);
		for (uint32_t x = 0; x < width * 2; x++) m->sdram[(to + y * width * 2 + x) & (GPARM_SDRAM - 1)] = pair[x & 3];
	}
	return true;
}
