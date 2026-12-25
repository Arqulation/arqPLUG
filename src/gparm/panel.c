// A display panel with a memory of its own (an ST7735 or one like it) on the display controller's memory
// interface, as small handhelds have: the control register's mode (bits 4-7 at D0500140) sends the word
// at +0x16C as a command (8) or as data (A), a byte a time with bit 13 set, or has the controller send
// frames itself from the frame buffer (C: every frame, D: one).
// Commands: 2A and 2B the window's columns and rows, 2C writes pixels to it, 3A their format. The way
// the memory is scanned (36) goes with how the glass is mounted, so the picture is as the program sends it.

#include "gparm.h"

static void panelPixel(struct GpArmPanel* p, uint16_t c) {
	if (p->x < GPARM_PANEL && p->y < GPARM_PANEL) p->pixels[p->y * GPARM_PANEL + p->x] = c;
	p->sent = p->sent < 0xFFFFFF ? p->sent + 1 : p->sent;
	if (p->x++ < p->x1) return;
	p->x = p->x0;
	if (p->y++ >= p->y1) p->y = p->y0;
}

static void panelCommand(struct GpArmPanel* p, uint8_t c) {
	p->command = c;
	p->count = 0;
	if (c != 0x2C) return;
	p->x = p->x0;
	p->y = p->y0;
	// The part shown: the largest window written to so far
	if (p->x1 < p->x0 || p->y1 < p->y0) return;
	unsigned const w = p->x1 - p->x0 + 1u, h = p->y1 - p->y0 + 1u;
	if (w * h > (unsigned) p->shownW * p->shownH && p->x1 < GPARM_PANEL && p->y1 < GPARM_PANEL) {
		p->shownX = p->x0;
		p->shownY = p->y0;
		p->shownW = (uint16_t) w;
		p->shownH = (uint16_t) h;
	}
}

static void panelData(struct GpArmPanel* p, uint8_t v) {
	unsigned const n = p->count++;
	switch (p->command) {
	case 0x2A: case 0x2B:
		if (n < 4) p->args[n] = v;
		if (n == 3) {
			uint16_t const from = (uint16_t) (p->args[0] << 8 | p->args[1]), to = (uint16_t) (p->args[2] << 8 | p->args[3]);
			if (p->command == 0x2A) {
				p->x0 = from;
				p->x1 = to;
			} else {
				p->y0 = from;
				p->y1 = to;
			}
		}
		break;
	case 0x3A: p->format = v & 7; break;
	case 0x2C:
		if (p->format == 6) {   // 18 bits a pixel, a byte a colour
			p->args[n % 3] = v;
			if (n % 3 == 2) {
				panelPixel(p, (uint16_t) ((p->args[0] & 0xF8) << 8 | (p->args[1] & 0xFC) << 3 | p->args[2] >> 3));
				p->count = 0;
			}
		} else {
			p->args[n & 1] = v;
			if (n & 1) {
				panelPixel(p, (uint16_t) (p->args[0] << 8 | p->args[1]));
				p->count = 0;
			}
		}
		break;
	default: break;
	}
}

// A frame sent by the controller: the window's pixels from the display's frame buffer
void gpArmPanelStream(struct GpArm* m) {
	struct GpArmPanel* const p = &m->s.panel;
	if (p->command != 0x2C || p->x1 < p->x0 || p->y1 < p->y0 || p->x1 >= GPARM_PANEL || p->y1 >= GPARM_PANEL) return;
	uint32_t const from = m->s.ppu[0x33C / 4], n = (p->x1 - p->x0 + 1u) * (p->y1 - p->y0 + 1u);
	p->x = p->x0;
	p->y = p->y0;
	for (uint32_t i = 0; i < n; i++) {
		uint32_t const a = (from + 2 * i) & (GPARM_SDRAM - 2);
		panelPixel(p, (uint16_t) (m->sdram[a] | m->sdram[a + 1] << 8));
	}
}

void gpArmPanelControl(struct GpArm* m, uint32_t v) {
	struct GpArmPanel* const p = &m->s.panel;
	uint32_t const word = m->s.ppu[0x16C / 4];
	if (!(v & 1)) return;
	switch (v >> 4 & 0xF) {
	case 0x8: panelCommand(p, (uint8_t) word); break;
	case 0xA:
		if (!(v & 0x2000)) panelData(p, (uint8_t) (word >> 8));
		panelData(p, (uint8_t) word);
		break;
	case 0xD: gpArmPanelStream(m); break;
	default: break;
	}
}

// Whether the picture is the panel's: a program has filled one
bool gpArmPanelShown(const struct GpArm* m) {
	struct GpArmPanel const* const p = &m->s.panel;
	return p->shownW >= 64 && p->shownH >= 64 && p->sent >= (uint32_t) p->shownW * p->shownH;
}
