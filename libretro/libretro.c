/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "libretro.h"
#include "options.h"
#include "osk.h"
#include "beena/beena.h"
#include "gparm/gparm.h"
#include "plug.h"
#include "stickdpad.h"
#include "typing.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// The libretro core: a set's archive (.zip or .7z, by MAME's name or by its files), the family and board
// picked by the set. The core takes the path, not the bytes: a clone's files may be in its parent's
// archive beside it.

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;

static struct Plug plug;
static bool loaded;

// Keys and values match saved configurations; labels are what the menu shows. The sections and their
// order are Arqulators' (docs/OPTIONS.md), the same in every arq emulator.
static struct retro_core_option_v2_definition optionDefinitions[] = {
	{ "arq_plug_smooth_speech", "Smooth Speech", NULL,
		"Takes the robotic edge off the voice of units with a speech chip, such as storybooks. Off: the voice as it's stored.",
		NULL, "audio", { { "enabled", "On" }, { "disabled", "Off" }, { NULL, NULL } }, "enabled" },
	{ "arq_plug_left_stick_dpad", "Left Stick as D-Pad", NULL,
		"The left stick presses the D-pad too. Off: the game ignores the left stick.",
		NULL, "input", { { "On", NULL }, { "Off", NULL }, { NULL, NULL } }, "On" },
	{ "arq_plug_osk", "On-Screen Keyboard", NULL,
		"L3 opens a keyboard over the picture, for units that have one. Each stick moves over half of it and L2 and R2 type, or the "
		"D-pad and A. Y holds a key down, X deletes and Start enters. On a touch screen, touch the keys.",
		NULL, "input", { { "enabled", "On" }, { "disabled", "Off" }, { NULL, NULL } }, "enabled" },
	{ "arq_plug_osk_thumbs", "Two-Thumb Typing", NULL,
		"How two thumbs type on the on-screen keyboard. Buttons, for a controller without sticks: the D-pad moves over the "
		"left half and A, B, X and Y over the right, and L and R type.",
		NULL, "input", { { "sticks", "Sticks" }, { "buttons", "Buttons" }, { NULL, NULL } }, "sticks" },
	{ "arq_plug_osk_type", "Keyboard Typing Buttons", NULL,
		"Which buttons press the highlighted keys of the on-screen keyboard. Auto: L2 and R2 with sticks, L and R with "
		"Two-Thumb Typing on Buttons. The other two take over what these did.",
		NULL, "input", { { "auto", "Auto" }, { "l_r", "L and R" }, { "l2_r2", "L2 and R2" }, { NULL, NULL } }, "auto" },
	{ "arq_plug_osk_opacity", "Keyboard Opacity", NULL,
		"How much of the picture the on-screen keyboard's keys hide. 100%: nothing shows through them.",
		NULL, "input", { OSK_OPACITY_VALUES, { NULL, NULL } }, "50" },
	{ "arq_plug_osk_place", "Keyboard Position", NULL,
		"Where the on-screen keyboard is over the picture. R3, or a touch on the arrow in its corner, moves it to the other "
		"end until the game is closed.",
		NULL, "input", { { "bottom", "Bottom" }, { "top", "Top" }, { NULL, NULL } }, "bottom" },
	{ NULL, NULL, NULL, NULL, NULL, NULL, { { NULL, NULL } }, NULL },
};

static struct retro_core_option_v2_category categories[] = {
	{ "audio", "Audio", "Sound filters." },
	{ "input", "Input", "Controllers." },
	{ NULL, NULL, NULL },
};

static struct retro_core_options_v2 options = { categories, optionDefinitions };

void retro_set_environment(retro_environment_t cb) {
	environ_cb = cb;
	bool noGame = false;
	cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &noGame);
	static const struct retro_controller_description pads[] = {
		{ "Controller", RETRO_DEVICE_JOYPAD },
	};
	static const struct retro_controller_info info[] = {
		{ pads, 1 }, { NULL, 0 },
	};
	cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*) info);
	optionsGive(cb, &options);
}

void retro_set_video_refresh(retro_video_refresh_t cb) {
	video_cb = cb;
}

void retro_set_audio_sample(retro_audio_sample_t cb) {
	(void) cb;
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) {
	audio_batch_cb = cb;
}

void retro_set_input_poll(retro_input_poll_t cb) {
	input_poll_cb = cb;
}

void retro_set_input_state(retro_input_state_t cb) {
	input_state_cb = cb;
}

void retro_init(void) {
}

void retro_deinit(void) {
}

unsigned retro_api_version(void) {
	return RETRO_API_VERSION;
}

void retro_get_system_info(struct retro_system_info* info) {
	memset(info, 0, sizeof(*info));
	info->library_name = "arqPLUG";
	info->library_version = "1.0";
	info->valid_extensions = "zip|7z";
	info->need_fullpath = true;
	info->block_extract = true;
}

void retro_get_system_av_info(struct retro_system_av_info* info) {
	memset(info, 0, sizeof(*info));
	const struct PlugFamilyInfo* const f = plugFamilyInfo(loaded ? plug.family : PLUG_FAMILY_SPG2XX);
	info->geometry = (struct retro_game_geometry) { f->width, f->height, PLUG_MAX_WIDTH, PLUG_MAX_HEIGHT,
		4.0f / 3.0f };
	if (loaded && (plugBoards[plug.game.set->board].flags & PLUG_BOARD_LCD_160)) {
		// A handheld's 160 by 128 LCD, square pixels
		info->geometry.base_width = 160;
		info->geometry.base_height = 128;
		info->geometry.aspect_ratio = 5.0f / 4.0f;
	}
	if (loaded && plug.gparm && plug.gparm->handheld) {
		// The GeneralPlus ARM pocket units' 128 by 128 LCD
		info->geometry.base_width = info->geometry.base_height = 128;
		info->geometry.aspect_ratio = 1.0f;
	}
	info->timing.fps = loaded ? plug.fps : f->fps;
	info->timing.sample_rate = f->soundRate;
}

void retro_set_controller_port_device(unsigned port, unsigned device) {
	(void) port;
	(void) device;
}

// A unit with a clock has the time of day from here, by the local time
static void setClock(void) {
	time_t const now = time(NULL);
	struct tm const* const t = localtime(&now);
	if (!t || t->tm_year < 105 || t->tm_year > 199) return;
	uint32_t days = (uint32_t) t->tm_yday;
	for (int year = 105; year < t->tm_year; year++) days += year % 4 ? 365 : 366;
	plugClock(&plug, days * 86400 + (uint32_t) (t->tm_hour * 3600 + t->tm_min * 60 + t->tm_sec));
}

void retro_reset(void) {
	if (loaded) {
		plugReset(&plug);
		setClock();
	}
}

// The RetroPad as it comes, until each board names its own controller's buttons
struct Button {
	unsigned id;
	uint16_t bit;
	const char* name;
};

static const struct Button buttons[] = {
	{ RETRO_DEVICE_ID_JOYPAD_UP, PLUG_UP, "Up" },
	{ RETRO_DEVICE_ID_JOYPAD_DOWN, PLUG_DOWN, "Down" },
	{ RETRO_DEVICE_ID_JOYPAD_LEFT, PLUG_LEFT, "Left" },
	{ RETRO_DEVICE_ID_JOYPAD_RIGHT, PLUG_RIGHT, "Right" },
	{ RETRO_DEVICE_ID_JOYPAD_A, PLUG_A, "A" },
	{ RETRO_DEVICE_ID_JOYPAD_B, PLUG_B, "B" },
	{ RETRO_DEVICE_ID_JOYPAD_X, PLUG_X, "X" },
	{ RETRO_DEVICE_ID_JOYPAD_Y, PLUG_Y, "Y" },
	{ RETRO_DEVICE_ID_JOYPAD_L, PLUG_L, "L" },
	{ RETRO_DEVICE_ID_JOYPAD_R, PLUG_R, "R" },
	{ RETRO_DEVICE_ID_JOYPAD_START, PLUG_START, "Start" },
	{ RETRO_DEVICE_ID_JOYPAD_SELECT, PLUG_SELECT, "Select" },
	{ RETRO_DEVICE_ID_JOYPAD_L2, PLUG_L2, "More Keys" },
	{ RETRO_DEVICE_ID_JOYPAD_R2, PLUG_R2, "Still More Keys" },
};

enum { BUTTONS = sizeof buttons / sizeof *buttons };

// The Beena's: a pen, the book's pages and the tablet's buttons
static const char* const beenaNames[BUTTONS] = { "Pad Up", "Pad Down", "Pad Left", "Pad Right", "Pen Touches", "Red Button (Left)",
	NULL, "Red Button (Right)", "Previous Page", "Next Page", NULL, "Pen: Tablet / Book", "D-Pad Is the Right Pad", NULL };

// What the left stick does: nothing, press the D-pad (Left Stick as D-Pad), or its own job on the board
enum StickJob { STICK_IDLE, STICK_DPAD, STICK_OWN };
static enum StickJob stickJob;

static enum StickJob findStickJob(void) {
	return plugStickUsed(&plug) ? STICK_OWN : optionIs(environ_cb, "arq_plug_left_stick_dpad", "Off") ? STICK_IDLE : STICK_DPAD;
}

static void describeButtons(void) {
	struct retro_input_descriptor descriptors[2 * BUTTONS + 5];
	bool const beena = plug.beena && !plug.beena->keys;
	for (size_t i = 0; i < BUTTONS; i++) {
		descriptors[i] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, buttons[i].id, buttons[i].name };
		if (beena && beenaNames[i]) descriptors[i].description = beenaNames[i];
		if (plug.beena && plug.beena->reader && buttons[i].bit == PLUG_R2) descriptors[i].description = "Hold a Card (L/R Choose, A Scans)";
	}
	size_t n = BUTTONS;
	if (stickJob != STICK_IDLE) {
		descriptors[n++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT,
			RETRO_DEVICE_ID_ANALOG_X, stickJob == STICK_DPAD ? "Left / Right" : "Stick X" };
		descriptors[n++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT,
			RETRO_DEVICE_ID_ANALOG_Y, stickJob == STICK_DPAD ? "Up / Down" : "Stick Y" };
	}
	if (plugSecondPlayer(&plug) && stickJob != STICK_OWN) {
		for (size_t i = 0; i < BUTTONS; i++) {
			descriptors[n++] = (struct retro_input_descriptor) { 1, RETRO_DEVICE_JOYPAD, 0, buttons[i].id, buttons[i].name };
		}
	} else if (plugSecondPlayer(&plug)) {
		descriptors[n++] = (struct retro_input_descriptor) { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Second Gun's Trigger" };
		descriptors[n++] = (struct retro_input_descriptor) { 1, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Second Gun X" };
		descriptors[n++] = (struct retro_input_descriptor) { 1, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Second Gun Y" };
	}
	descriptors[n] = (struct retro_input_descriptor) { 0, 0, 0, 0, NULL };
	environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, descriptors);
}

// A unit with a keyboard of its own is typed on with the computer's, by where the keys are on a US one
static const struct {
	uint16_t key;
	uint8_t bit;
} typedKeys[] = {
	{ RETROK_MINUS, PLUG_KEY_MINUS }, { RETROK_EQUALS, PLUG_KEY_CARET }, { RETROK_CARET, PLUG_KEY_CARET },
	{ RETROK_LEFTBRACKET, PLUG_KEY_AT }, { RETROK_AT, PLUG_KEY_AT }, { RETROK_RIGHTBRACKET, PLUG_KEY_BRACKET },
	{ RETROK_SEMICOLON, PLUG_KEY_SEMICOLON }, { RETROK_QUOTE, PLUG_KEY_COLON }, { RETROK_COLON, PLUG_KEY_COLON },
	{ RETROK_COMMA, PLUG_KEY_COMMA }, { RETROK_PERIOD, PLUG_KEY_PERIOD }, { RETROK_SLASH, PLUG_KEY_SLASH },
	{ RETROK_BACKSLASH, PLUG_KEY_RO }, { RETROK_UNDERSCORE, PLUG_KEY_RO }, { RETROK_SPACE, PLUG_KEY_SPACE },
	{ RETROK_LSHIFT, PLUG_KEY_SHIFT }, { RETROK_RSHIFT, PLUG_KEY_SHIFT }, { RETROK_BACKSPACE, PLUG_KEY_ERASE },
	{ RETROK_RETURN, PLUG_KEY_ENTER }, { RETROK_HOME, PLUG_KEY_HOME },
	{ RETROK_TAB, PLUG_KEY_MODE }, { RETROK_LCTRL, PLUG_KEY_SMALL },
};
// and its keys that have a button
static const struct {
	uint16_t key, bit;
} typedButtons[] = {
	{ RETROK_UP, PLUG_UP }, { RETROK_DOWN, PLUG_DOWN }, { RETROK_LEFT, PLUG_LEFT }, { RETROK_RIGHT, PLUG_RIGHT },
	{ RETROK_PAGEUP, PLUG_L }, { RETROK_PAGEDOWN, PLUG_R },
};

static bool keyHeld(unsigned key) {
	return input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, key);
}

static void typeKeys(void) {
	plug.typed = 0;
	if (!plug.keyboard) return;
	typingAdd(&plug);
	for (unsigned i = 0; i < 26; i++) {
		if (keyHeld(RETROK_a + i)) plug.typed |= 1ull << (PLUG_KEY_A + i);
	}
	for (unsigned i = 0; i < 10; i++) {
		if (keyHeld(RETROK_0 + i)) plug.typed |= 1ull << (PLUG_KEY_0 + i);
	}
	for (size_t i = 0; i < sizeof typedKeys / sizeof *typedKeys; i++) {
		if (keyHeld(typedKeys[i].key)) plug.typed |= 1ull << typedKeys[i].bit;
	}
	for (size_t i = 0; i < sizeof typedButtons / sizeof *typedButtons; i++) {
		if (keyHeld(typedButtons[i].key)) plug.buttons |= typedButtons[i].bit;
	}
}

// The keys are read as they're held. Asking for this tells the app that its keyboard types here
static void RETRO_CALLCONV keyEvent(bool down, unsigned key, uint32_t character, uint16_t modifiers) {
	(void) down;
	(void) key;
	(void) character;
	(void) modifiers;
}

static bool typingShown;   // the on-screen keyboard is there to be opened

static void useTyping(void) {
	bool const wanted = loaded && plug.keyboard && !optionIs(environ_cb, "arq_plug_osk", "disabled");
	oskPadThumbs(optionIs(environ_cb, "arq_plug_osk_thumbs", "buttons"));
	oskTypeWith(optionIs(environ_cb, "arq_plug_osk_type", "l_r")     ? OSK_TYPE_L_R
	            : optionIs(environ_cb, "arq_plug_osk_type", "l2_r2") ? OSK_TYPE_L2_R2
	                                                                 : OSK_TYPE_AUTO);
	char const* const opacity = optionValue(environ_cb, "arq_plug_osk_opacity");
	oskOpacity(opacity ? (unsigned) atoi(opacity) : 50);
	oskAtTop(optionIs(environ_cb, "arq_plug_osk_place", "top"));
	oskSquarePixels(loaded && plug.gparm);   // (their panels', at any size)
	if (wanted != typingShown) {
		typingShown = wanted;
		typingUse(wanted ? plug.keyboard : PLUG_KEYBOARD_NONE);
	}
}

// The picture with the keyboard over it, in a copy: some units draw only what changed
static const uint32_t* withTyping(void) {
	static uint32_t copy[PLUG_MAX_WIDTH * PLUG_MAX_HEIGHT];
	if (!oskOpen()) return plug.picture;
	memcpy(copy, plug.picture, (size_t) plug.width * plug.height * sizeof *copy);
	oskDraw32(copy, plug.width, plug.width, plug.height);
	return copy;
}

static unsigned shownWidth, shownHeight;   // the picture's size as the frontend last heard it

void retro_run(void) {
	input_poll_cb();
	optionsRefresh(environ_cb);
	enum StickJob const job = findStickJob();
	if (job != stickJob) {
		stickJob = job;
		describeButtons();
	}
	useTyping();
	if (typingShown) {
		oskUpdate(oskButtons(input_state_cb, 0, input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3)));
	}
	bool const typing = typingShown && oskTakesPad();   // the unit's pad and touch screen wait meanwhile
	unsigned const stickHeld = job == STICK_DPAD && !typing ? stickDpadHeld(input_state_cb, 0) : 0;
	uint16_t held = 0;
	for (size_t i = 0; i < BUTTONS && !typing; i++) {
		if ((stickHeld >> buttons[i].id & 1) || input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, buttons[i].id)) {
			held |= buttons[i].bit;
		}
	}
	plug.plainSpeech = optionIs(environ_cb, "arq_plug_smooth_speech", "disabled");
	plug.buttons = held;
	plug.stick[0] = typing ? 0 : input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
	plug.stick[1] = typing ? 0 : input_state_cb(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
	if (plug.touch && !typing && input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_PRESSED)) {
		plug.stick[0] = input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_X);
		plug.stick[1] = input_state_cb(0, RETRO_DEVICE_POINTER, 0, RETRO_DEVICE_ID_POINTER_Y);
		plug.buttons |= PLUG_A | PLUG_POINT;
	}
	if (plugSecondPlayer(&plug)) {
		plug.buttons2 = 0;
		for (size_t i = 0; i < BUTTONS; i++) {
			plug.buttons2 |= input_state_cb(1, RETRO_DEVICE_JOYPAD, 0, buttons[i].id) ? buttons[i].bit : 0;
		}
		plug.stick2[0] = input_state_cb(1, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X);
		plug.stick2[1] = input_state_cb(1, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y);
	}
	typeKeys();
	plugRunFrame(&plug);
	if (plug.soundFrames) {
		audio_batch_cb(plug.sound, plug.soundFrames);
	}
	if (plug.gparm && (plug.width != shownWidth || plug.height != shownHeight)) {
		// These units' panels have square pixels, upright or wide, and their programs choose the size
		shownWidth = plug.width;
		shownHeight = plug.height;
		struct retro_game_geometry shape = { plug.width, plug.height, PLUG_MAX_WIDTH, PLUG_MAX_HEIGHT, (float) plug.width / (float) plug.height };
		environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &shape);
	}
	video_cb(withTyping(), plug.width, plug.height, plug.width * sizeof(uint32_t));
}

bool retro_load_game(const struct retro_game_info* game) {
	loaded = false;
	shownWidth = shownHeight = 0;
	if (!game || !game->path) {
		return false;
	}
	enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
	if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format)) {
		return false;
	}
	if (!plugLoad(&plug, game->path)) {
		static char text[600];
		snprintf(text, sizeof text, "arqPLUG: %s", plug.game.problem);
		struct retro_message message = { text, 480 };
		environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
		return false;
	}
	loaded = true;
	setClock();
	if (plug.beena && !plug.beena->keys) {
		struct retro_message message = { "L and R turn the book's pages; Select moves the pen between the tablet and the book", 480 };
		environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
	}
	stickJob = findStickJob();
	describeButtons();
	if (plug.keyboard) {
		static struct retro_keyboard_callback keyboard = { keyEvent };
		environ_cb(RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK, &keyboard);
	}
	return true;
}

bool retro_load_game_special(unsigned type, const struct retro_game_info* info, size_t num) {
	(void) type;
	(void) info;
	(void) num;
	return false;
}

void retro_unload_game(void) {
	if (loaded) {
		plugUnload(&plug);
		loaded = false;
		typingShown = false;
		oskUse(NULL, 0);
	}
}

unsigned retro_get_region(void) {
	return RETRO_REGION_NTSC;
}

size_t retro_serialize_size(void) {
	return loaded ? plugStateSize(&plug) + (plug.keyboard ? OSK_STATE_SIZE : 0) : 0;
}

bool retro_serialize(void* data, size_t size) {
	if (!loaded || size < retro_serialize_size()) {
		return false;
	}
	plugSave(&plug, data);
	if (plug.keyboard) oskSave((uint8_t*) data + plugStateSize(&plug));
	return true;
}

bool retro_unserialize(const void* data, size_t size) {
	if (!loaded || !plugLoadState(&plug, data, size)) return false;
	if (plug.keyboard) {   // (a state from before the on-screen keyboard ends here)
		size_t const own = plugStateSize(&plug);
		oskLoad((const uint8_t*) data + own, size - own);
	}
	return true;
}

void retro_cheat_reset(void) {
}

void retro_cheat_set(unsigned index, bool enabled, const char* code) {
	(void) index;
	(void) enabled;
	(void) code;
}

// The save (the board's EEPROM or flash) and the chip's RAM
static void* memory(unsigned id, size_t* size) {
	*size = 0;
	if (!loaded) {
		return NULL;
	}
	switch (id) {
	case RETRO_MEMORY_SAVE_RAM: return plugMemory(&plug, PLUG_MEMORY_SAVE, size);
	case RETRO_MEMORY_SYSTEM_RAM: return plugMemory(&plug, PLUG_MEMORY_RAM, size);
	default: return NULL;
	}
}

void* retro_get_memory_data(unsigned id) {
	size_t size;
	return memory(id, &size);
}

size_t retro_get_memory_size(unsigned id) {
	size_t size;
	memory(id, &size);
	return size;
}
