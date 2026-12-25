// The motion sensor some GeneralPlus ARM handhelds carry, on an I2C bus the program works by hand: data
// on port C's pin 6, the clock on pin 7. Two kinds are met, told apart by their address, and both answer
// here, as each program asks only for its own: at 19 a Silan SC7A20 (registers as ST's LIS2DH: ID 11 at
// 0F, the range at 23, the axes at 28), at 18 a Bosch BMA25x (ID FA at 00, the axes at 02, the range at
// 0F). The unit lies flat and still: 1 g on the Z axis.

#include "gparm.h"

#include <string.h>

#define PIN_DATA 0x40u
#define PIN_CLOCK 0x80u

static int16_t const flat = 16384;   // 1 g at the finest range, 2 g

static uint8_t sensorGet(const struct GpArmSensor* s, uint8_t reg) {
	reg &= 0x7F;
	if (s->device) {   // SC7A20
		int16_t const z = (int16_t) (flat >> (s->reg[1][0x23] >> 4 & 3));
		switch (reg) {
		case 0x0F: return 0x11;
		case 0x27: return 0x0F;   // new data on every axis
		case 0x28: case 0x29: case 0x2A: case 0x2B: return 0;
		case 0x2C: return (uint8_t) (z & 0xF0);
		case 0x2D: return (uint8_t) (z >> 8);
		default: return s->reg[1][reg];
		}
	}
	uint8_t const range = s->reg[0][0x0F] & 0xF;
	int16_t const z = (int16_t) (flat >> (range == 0xC ? 3 : range == 8 ? 2 : range == 5 ? 1 : 0));
	switch (reg) {
	case 0x00: return 0xFA;
	case 0x02: case 0x04: return 1;   // (bit 0: new data)
	case 0x03: case 0x05: return 0;
	case 0x06: return (uint8_t) ((z & 0xF0) | 1);
	case 0x07: return (uint8_t) (z >> 8);
	default: return s->reg[0][reg];
	}
}

static void sensorPut(struct GpArmSensor* s, uint8_t reg, uint8_t v) {
	reg &= 0x7F;
	if (!s->device && reg == 0x14) {   // a soft reset
		if (v == 0xB6) memset(s->reg[0], 0, sizeof s->reg[0]);
		return;
	}
	s->reg[s->device][reg] = v;
}

void gpArmSensorReset(struct GpArm* m) {
	memset(&m->s.sensor, 0, sizeof m->s.sensor);
	m->s.sensor.data = m->s.sensor.clock = m->s.sensor.out = true;
}

// The bus after the program moved a pin: the levels it puts on the data and clock lines
void gpArmSensorPins(struct GpArm* m, uint32_t level, uint32_t outputs) {
	struct GpArmSensor* const s = &m->s.sensor;
	bool const data = !(outputs & PIN_DATA) || (level & PIN_DATA);
	bool const clock = !(outputs & PIN_CLOCK) || (level & PIN_CLOCK);
	bool const wasData = s->data, wasClock = s->clock;
	s->data = data;
	s->clock = clock;
	if (clock && wasClock) {
		if (data != wasData) {   // the data line moved with the clock high: falling a start, rising a stop
			s->phase = data ? SENSOR_IDLE : SENSOR_ADDRESS;
			s->bits = 0;
			s->out = true;
		}
		return;
	}
	if (clock == wasClock || s->phase == SENSOR_IDLE) return;
	if (clock) {   // rising: a bit is taken; the ninth is the acknowledge
		if (s->bits < 8) {
			if (s->phase != SENSOR_READ) s->shift = (uint8_t) (s->shift << 1 | data);
		} else if (s->phase == SENSOR_READ && data) {
			s->phase = SENSOR_IDLE;   // the program wants no more
		}
		s->bits++;
		return;
	}
	if (s->bits == 8 && s->phase != SENSOR_READ) {   // falling after a byte: it is acted on and acknowledged
		switch (s->phase) {
		case SENSOR_ADDRESS:
			if ((s->shift >> 1 & ~1u) != 0x18) {
				s->phase = SENSOR_IDLE;
				return;
			}
			s->device = s->shift >> 1 & 1;
			s->next = (s->shift & 1) ? SENSOR_READ : SENSOR_INDEX;
			break;
		case SENSOR_INDEX:
			s->index = s->shift;
			s->next = SENSOR_WRITE;
			break;
		default:
			sensorPut(s, s->index++, s->shift);
			s->next = SENSOR_WRITE;
			break;
		}
		s->out = false;
		return;
	}
	if (s->bits == 9) {   // falling after the acknowledge: on to the next byte
		s->bits = 0;
		s->out = true;
		if (s->phase != SENSOR_READ) s->phase = s->next;
		if (s->phase == SENSOR_READ) s->shift = sensorGet(s, s->index++);
	}
	if (s->phase == SENSOR_READ) s->out = s->bits < 8 ? s->shift >> (7 - s->bits) & 1 : true;
}
