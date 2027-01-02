#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Makes src/regions.h and src/sets.inc, arqPLUG's table of the sets it knows, from MAME's ROM lists.

    tools/mksets.py MAME_SOURCE src

writes src/regions.h (the regions, by MAME's tags) and src/sets.inc (the sets and their steps).

MAME_SOURCE is a MAME source tree (0.289, the version the table was made from). Only the plug-and-play
drivers are read: src/mame/tvgames/*.cpp and src/mame/nintendo/vt1682.cpp. The NES-on-a-chip sets
(nes_vt*.cpp) are arqNES's and aren't read. From each driver: every set's ROM_START block and its
CONS, COMP or SYST line (its parent, its machine configuration, its init and whether MAME marks it not
working).

The table holds no names. A set is known by the CRC-32 of its name (the zip's name without .zip or .7z,
in lower case) and its parent by the CRC-32 of the parent's, so a clone's archive can find its parent's
in the same folder. A ROM is kept as MAME lists it, with the CRC-32 of its file's name in place of the
name: its CRC, its size and where it goes, as steps for src/sets.c to follow. The machine
configuration, the input ports and the init are kept as the CRC-32s of their names too, for each
family to pick its board by.

Each set's input ports (its INPUT_PORTS_START block, with the blocks it includes and modifies) go in a
table of their own: what ports P1, P2 and P3 read with nothing pressed (active-low bits set, switches
at their defaults), and the bit of the first player's joystick and buttons that Plug's buttons press.

Each set's machine configuration, followed through the configurations it builds on, goes in a table of
boards: its program address map (how big the ROM's window is, whether it repeats, and any RAM with
it), its I2C EEPROM's size, whether the RAM is kept by a battery and whether it's a PAL board. A map
that does more than that (banking, flash, its own handlers) is marked custom for the family to build.

It stops on any ROM macro, region flag or entry line it doesn't know, so a new one is seen at once.
"""

import glob
import os
import re
import sys
import xml.etree.ElementTree as ET
import zlib

# The families, by driver file (src/plug.h): the first prefix that matches.
FAMILIES = [
	("spg2xx", "PLUG_FAMILY_SPG2XX"),
	("spg110.cpp", "PLUG_FAMILY_SPG110"),
	("spg29x", "PLUG_FAMILY_SPG29X"),
	("generalplus_gpl16250", "PLUG_FAMILY_GPL16250"),
	("generalplus_gpl32612", "PLUG_FAMILY_GPARM"),
	("generalplus_gp327902", "PLUG_FAMILY_GPARM"),
	("generalplus_gpm453x", "PLUG_FAMILY_GPARM"),
	("magiceyes_pollux", "PLUG_FAMILY_POLLUX"),
	("xavix2.cpp", "PLUG_FAMILY_XAVIX2"),
	("xavix", "PLUG_FAMILY_XAVIX"),
	("elan", "PLUG_FAMILY_ELAN"),
	("vt1682.cpp", "PLUG_FAMILY_VT1682"),
	("sega_beena.cpp", "PLUG_FAMILY_BEENA"),
]

# How each load macro spreads a file: bytes at a time, reversed or not, bytes passed over after each.
LOADS = {
	"ROM_LOAD": (1, False, 0),
	"ROM_LOAD16_WORD_SWAP": (2, True, 0),
	"ROM_LOAD32_DWORD": (4, False, 0),
}

# The region macros, and whether the region is big-endian (MAME keeps those in the host's order, which
# src/sets.c does as a little-endian host would).
REGION_MACROS = {
	"ROM_REGION": None,
	"ROM_REGION16_BE": "PLUG_REGION_BE16",
	"ROM_REGION32_LE": None,
	"ROM_REGION32_BE": "PLUG_REGION_BE32",
}

TAGS = []  # the region tags met, in order: their index is their PLUG_R_ number


def crc(text):
	return zlib.crc32(text.lower().encode())


def strip_comments(text):
	text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
	return re.sub(r"//[^\n]*", "", text)


def split_args(s):
	"""A macro call's arguments, split at the commas outside parentheses and quotes."""
	args, depth, cur, quoted = [], 0, "", False
	for ch in s:
		if ch == '"':
			quoted = not quoted
		if not quoted and ch == "(":
			depth += 1
		elif not quoted and ch == ")":
			depth -= 1
		if ch == "," and depth == 0 and not quoted:
			args.append(cur.strip())
			cur = ""
		else:
			cur += ch
	if cur.strip():
		args.append(cur.strip())
	return args


def calls(body):
	"""The macro calls in a block, in order: (name, arguments)."""
	out = []
	i = 0
	for m in re.finditer(r"\b([A-Z][A-Z0-9_]*)\s*\(", body):
		if m.start() < i:
			continue
		depth, j = 1, m.end()
		while depth and j < len(body):
			depth += {"(": 1, ")": -1}.get(body[j], 0)
			j += 1
		out.append((m.group(1), split_args(body[m.end():j - 1])))
		i = j
	return out


def number(s):
	return int(s, 0)


def hash_of(arg):
	m = re.search(r"CRC\(\s*([0-9a-fA-F]+)\s*\)", arg)
	flags = []
	if "BAD_DUMP" in arg:
		flags.append("PLUG_ROM_BADDUMP")
	if "NO_DUMP" in arg:
		flags.append("PLUG_ROM_NODUMP")
	return (int(m.group(1), 16) if m else 0), flags


def tag_index(tag):
	if tag not in TAGS:
		TAGS.append(tag)
	return TAGS.index(tag)


def region_flags(macro, arg, name):
	"""A region's fill and byte order, from its macro and its flags."""
	flags = [REGION_MACROS[macro]] if REGION_MACROS[macro] else []
	words = [w.strip() for w in arg.split("|")]
	fill = 0
	for w in words:
		if w in ("0", "ROMREGION_ERASE00", "ROMREGION_LE", "ROMREGION_32BIT"):
			continue
		if w == "ROMREGION_ERASEFF":
			fill = 0xFF
		else:
			sys.exit("mksets: set %08x: unknown region flag %s" % (crc(name), w))
	return fill, flags


def steps_of(name, body):
	"""A set's ROM_START block as steps: (op, region, name, crc, offset, length, group, skip, flags, file size)."""
	steps = []
	region = None
	last = None  # the last file loaded: its step's index, group, skip and flags
	file_used = 0
	disk = False
	for macro, args in body:
		if macro in ("DISK_REGION", "DISK_IMAGE", "DISK_IMAGE_READONLY"):
			# A CD or DVD image: a CHD, which a set's archive doesn't hold.
			disk = True
			region = None
			last = None
			continue
		if macro in REGION_MACROS:
			region = tag_index(args[1].strip('"'))
			fill, flags = region_flags(macro, args[2] if len(args) > 2 else "0", name)
			steps.append(["PLUG_STEP_REGION", region, 0, fill, 0, number(args[0]), 1, 0, flags])
			last = None
			continue
		if region is None:
			sys.exit("mksets: set %08x: %s before any region" % (crc(name), macro))
		if macro in LOADS:
			group, reverse, skip = LOADS[macro]
			file_crc, flags = hash_of(args[3])
			length = number(args[2])
			f = (["PLUG_ROM_SWAP"] if reverse else []) + flags
			steps.append(["PLUG_STEP_LOAD", region, crc(args[0].strip('"')), file_crc, number(args[1]), length, group, skip, f,
				length])
			last = (len(steps) - 1, group, skip, f)
			file_used = length
		elif macro in ("ROM_CONTINUE", "ROM_RELOAD", "ROM_IGNORE"):
			if last is None:
				sys.exit("mksets: set %08x: %s with no file before it" % (crc(name), macro))
			index, group, skip, f = last
			first = steps[index]
			if macro == "ROM_IGNORE":
				file_used += number(args[0])
				steps.append(["PLUG_STEP_IGNORE", region, first[2], first[3], 0, number(args[0]), group, skip, list(f)])
			elif macro == "ROM_CONTINUE":
				file_used += number(args[1])
				steps.append(["PLUG_STEP_CONTINUE", region, first[2], first[3], number(args[0]), number(args[1]), group, skip,
					list(f)])
			else:
				steps.append(["PLUG_STEP_RELOAD", region, first[2], first[3], number(args[0]), number(args[1]), group, skip,
					list(f)])
			# The file's whole size is what its first step finds it by.
			steps[index][9] = max(steps[index][9], file_used)
		elif macro == "ROM_FILL":
			steps.append(["PLUG_STEP_FILL", region, 0, number(args[2]), number(args[0]), number(args[1]), 1, 0, []])
			last = None
		elif macro == "ROM_COPY":
			source = tag_index(args[0].strip('"'))
			steps.append(["PLUG_STEP_COPY", region, 0, number(args[1]), number(args[2]), number(args[3]), 1, 0, [str(source)]])
			last = None
		else:
			sys.exit("mksets: set %08x: unknown ROM macro %s" % (crc(name), macro))
	return steps, disk


ENTRY = re.compile(r"^\s*(CONS|COMP|SYST)\s*\((.*)\)\s*$", re.M)


def entries(text, name):
	"""A driver's entry lines: (set, parent, machine configuration, input ports, class, init, flags)."""
	out = []
	for m in ENTRY.finditer(text):
		a = split_args(m.group(2))
		# year, name, parent, compat, machine, input, class, init, company, title, flags
		if len(a) != 11:
			sys.exit("mksets: an entry line in %s wasn't understood" % name)
		out.append((a[1], a[2], a[4], a[5], a[6], a[7], a[10]))
	if len(out) != len(re.findall(r"^\s*(?:CONS|COMP|SYST)\s*\(", text, re.M)):
		sys.exit("mksets: an entry line in %s wasn't understood" % name)
	return out


PORT_TAGS = ["P1", "P2", "P3"]

# MAME's input types for Plug's buttons, in the order of PLUG_UP to PLUG_SELECT (src/plug.h)
BUTTON_TYPES = [
	["IPT_JOYSTICK_UP"], ["IPT_JOYSTICK_DOWN"], ["IPT_JOYSTICK_LEFT"], ["IPT_JOYSTICK_RIGHT"],
	["IPT_BUTTON1"], ["IPT_BUTTON2"], ["IPT_BUTTON3"], ["IPT_BUTTON4"], ["IPT_BUTTON5"], ["IPT_BUTTON6"],
	["IPT_START", "IPT_START1"], ["IPT_SELECT"],
]
PLUG_START = 10


def port_blocks(text):
	"""A driver's INPUT_PORTS_START blocks: name to macro calls."""
	return {m.group(1): calls(m.group(2)) for m in
		re.finditer(r"INPUT_PORTS_START\(\s*(\w+)\s*\)(.*?)INPUT_PORTS_END", text, re.S)}


def resolve_ports(blocks, name, seen=()):
	"""A block's ports, includes and modifies applied: tag to fields, each a dict."""
	if name in seen or name not in blocks:
		sys.exit("mksets: input ports %08x can't be resolved" % crc(name))
	ports, tag, field = {}, None, None
	for macro, args in blocks[name]:
		if macro == "PORT_INCLUDE":
			for t, fields in resolve_ports(blocks, args[0], seen + (name,)).items():
				ports[t] = [dict(f) for f in fields]
		elif macro == "PORT_START":
			tag = args[0].strip('"')
			ports[tag] = []
		elif macro == "PORT_MODIFY":
			tag = args[0].strip('"')
			ports.setdefault(tag, [])
		elif macro in ("PORT_BIT", "PORT_DIPNAME", "PORT_CONFNAME"):
			if tag is None:
				sys.exit("mksets: input ports %08x: a field before any port" % crc(name))
			mask = number(args[0])
			for f in ports[tag]:
				f["mask"] &= ~mask
			ports[tag] = [f for f in ports[tag] if f["mask"]]
			if macro == "PORT_BIT":
				field = {"mask": mask, "low": args[1] == "IP_ACTIVE_LOW", "type": args[2], "player": 1, "name": "",
					"default": None, "custom": False}
			else:
				field = {"mask": mask, "low": False, "type": "DIP", "player": 1, "name": "", "default": number(args[1]),
					"custom": False}
			ports[tag].append(field)
		elif macro == "PORT_PLAYER" and field:
			field["player"] = number(args[0])
		elif macro == "PORT_NAME" and field:
			field["name"] = args[0].strip('"')
		elif macro in ("PORT_READ_LINE_MEMBER", "PORT_READ_LINE_DEVICE_MEMBER", "PORT_CUSTOM_MEMBER") and field:
			field["custom"] = True
			m = re.search(r"\w+::(\w+)", args[0]) if macro == "PORT_CUSTOM_MEMBER" else None
			field["member"] = m.group(1) if m else None
	return ports


def ports_entry(ports):
	"""A resolved block as its table entry: the idle values, the bits the board drives (all but those
	marked unused or not described), then each button's port and mask.

	The first player's joystick is Plug's pad. A button named as a menu or pause is Plug's Start (when
	no start button is), and the other buttons, by their numbers, are A, B, X, Y, L and R."""
	idle = [0, 0, 0]
	driven = [0, 0, 0]
	buttons = [(0xFF, 0)] * len(BUTTON_TYPES)
	pressed = []
	tags = PORT_TAGS if any(tag in ports for tag in PORT_TAGS) else ["IN0", "IN1", "IN2"] if "IN0" in ports else ["PA", "PB", "PC"]
	for i, tag in enumerate(tags):
		for f in ports.get(tag, []):
			if f["type"] != "IPT_UNUSED":
				driven[i] |= f["mask"]
			if f["default"] is not None:
				idle[i] |= f["default"] & f["mask"]
			elif f["low"] and not f["custom"]:
				idle[i] |= f["mask"]
			if f["player"] == 1 and not f["custom"]:
				pressed.append((i, f))
	for b, types in enumerate(BUTTON_TYPES):
		if b in range(4, 10):
			continue
		for i, f in pressed:
			if f["type"] in types:
				buttons[b] = (i, f["mask"])
				break
	numbered = sorted(((int(f["type"][10:]), i, f) for i, f in pressed if re.fullmatch(r"IPT_BUTTON\d+", f["type"])), key=lambda x: x[:2])
	if buttons[PLUG_START][0] == 0xFF:
		for n, i, f in numbered:
			if re.search(r"menu|pause", f["name"], re.I):
				buttons[PLUG_START] = (i, f["mask"])
				numbered = [x for x in numbered if x[2] is not f]
				break
	for b, (n, i, f) in zip(range(4, 10), numbered):
		buttons[b] = (i, f["mask"])
	return (tuple(idle), tuple(driven), tuple(buttons))


EEPROMS = {"01": 128, "02": 256, "04": 512, "08": 1024, "16": 2048}


def config_bodies(text):
	"""A driver's machine configurations and address maps: name to body."""
	configs = {m.group(1): m.group(2) for m in
		re.finditer(r"void\s+\w+::(\w+)\s*\(\s*machine_config\s*&\s*config\s*\)\s*\{(.*?)\n\}", text, re.S)}
	# A map by its name, and by its class and name where two classes share a name
	maps = {}
	for m in re.finditer(r"void\s+(\w+)::(\w+)\s*\(\s*address_map\s*&\s*map\s*\)\s*\{(.*?)\n\}", text, re.S):
		maps[m.group(2)] = maps[m.group(1) + "::" + m.group(2)] = m.group(3)
	return configs, maps


def board_of(name, configs, maps, base_configs, base_maps, seen=()):
	"""A machine configuration's board: a dict of map, eeprom, pal, nvram, adc, what each ADC channel
	reads (an input port's name, or the function that reads it) and the chip's sprites."""
	if name in seen:
		sys.exit("mksets: machine %08x calls itself" % crc(name))
	board = {"map": None, "eeprom": 0, "microwire": False, "pal": False, "nvram": False, "adc": 0, "adc_from": {}, "sprites": 0, "port_out": {}}
	body = configs.get(name, base_configs.get(name))
	if body is None:
		return board
	for line in body.split(";"):
		m = re.match(r"\s*(\w+)\s*\(\s*config\s*\)\s*$", line)
		if m and (m.group(1) in configs or m.group(1) in base_configs):
			for k, v in board_of(m.group(1), configs, maps, base_configs, base_maps, seen + (name,)).items():
				if k == "adc":
					board[k] |= v
				elif k in ("adc_from", "port_out"):
					board[k].update(v)
				elif v:
					board[k] = v
			continue
		m = re.search(r"adc_in\s*<\s*(\d)\s*>\s*\(\s*\)\s*\.\s*set(_ioport)?\s*\(\s*(?:\"(\w+)\"|FUNC\s*\(\s*\w+::(\w+))?", line)
		if m:
			board["adc"] |= 1 << int(m.group(1))
			board["adc_from"][int(m.group(1))] = m.group(3) or m.group(4)
		m = re.search(r"port([abc])_out\s*\(\s*\)\s*\.\s*set\s*\(\s*FUNC\s*\(\s*(\w+::\w+)", line)
		if m:
			board["port_out"]["abc".index(m.group(1))] = m.group(2)
		m = re.search(r"set_addrmap\s*\(\s*AS_PROGRAM\s*,\s*&\s*(\w+)::(\w+)\s*\)", line)
		if m:
			qualified = m.group(1) + "::" + m.group(2)
			board["map"] = qualified if qualified in maps else m.group(2)
		m = re.search(r"\b(SPG24X|SPG2XX_128|SPG28X)\s*\(\s*config", line)
		if m:
			board["sprites"] = {"SPG24X": 256, "SPG2XX_128": 128, "SPG28X": 64}[m.group(1)]
		m = re.search(r"\bI2C_24C(\d\d)\s*\(", line)
		if m:
			board["eeprom"] = EEPROMS[m.group(1)]
		if re.search(r"\bEEPROM_93C66_16BIT\s*\(", line):
			board["microwire"] = True
		if re.search(r"set_pal\s*\(\s*true\s*\)|set_refresh_hz\s*\(\s*50\s*\)", line):
			board["pal"] = True
		if re.search(r"\bNVRAM\s*\(", line):
			board["nvram"] = True
	return board


def pedal_port(source, text, ports):
	"""The most the set's port an ADC channel reads gives if it's a pedal's, directly or through a member
	reading one (as a pinball plunger is); 0 if it isn't."""
	for f in ports.get(source, []):
		if f["type"] == "IPT_PEDAL":
			return f["mask"]
		body = re.search(r"::%s\s*\(\s*\)\s*\{([^{}]*)\}" % f["member"], text) if f.get("member") else None
		real = re.search(r"ioport\s*\(\s*\"(\w+)\"\s*\)", body.group(1)) if body else None
		if real and any(g["type"] == "IPT_PEDAL" for g in ports.get(real.group(1), [])):
			return f["mask"]
	return 0


def adc_axes(board, text, ports):
	"""The ADC channels reading a stick's X and its Y, and those of them turned around: from the type of
	the input port each reads, directly or through a function (its ioport() or a finder's port)."""
	finders = dict(re.findall(r"\b(m_\w+)\s*\(\s*\*\s*this\s*,\s*\"(\w+)\"\s*\)", text))
	x = y = turned = pedal = most = 0
	for channel, source in board["adc_from"].items():
		if pedal_port(source, text, ports):
			pedal |= 1 << channel
			most = max(most, pedal_port(source, text, ports))
			continue
		port = source
		m = re.search(r"\b%s\s*\(\s*\)\s*\{([^{}]*)\}" % source, text) if source else None
		if m:
			r = re.search(r"ioport\s*\(\s*\"(\w+)\"\s*\)|\b(m_\w+)\s*->\s*read\s*\(", m.group(1))
			port = (r.group(1) or finders.get(r.group(2))) if r else None
		m = re.search(r"PORT_START\s*\(\s*\"%s\"\s*\)\s*PORT_BIT\s*\(([^\n]*)" % port, text) if port else None
		if not m:
			continue
		kind = re.search(r"IPT_(\w+)", m.group(1))
		kind = kind.group(1) if kind else ""
		if kind.endswith("_X") or kind in ("PADDLE", "DIAL"):
			x |= 1 << channel
		elif kind.endswith("_Y") or kind in ("PADDLE_V", "DIAL_V"):
			y |= 1 << channel
		else:
			continue
		if re.search(r"PORT_(INVERT|REVERSE)\b", m.group(1)):
			turned |= 1 << channel
	return x, y, turned, pedal, most


def eeprom_wiring(board, text):
	"""The port an I2C EEPROM hangs on and its SDA and SCL bits, from the function that writes the port's
	pins to it: port C's bits 0 and 1 where none does. A 93C66's port and its DI, CLK, CS and DO bits,
	DO from the function reading it."""
	bit = r"\s*\(\s*BIT\s*\([^,]*,\s*(\d+)\s*\)"
	for port, fn in sorted(board["port_out"].items()):
		m = re.search(r"\b%s\s*\([^)]*\)\s*\{(.*?)\n\}" % re.escape(fn), text, re.S)
		if not m:
			continue
		if board["microwire"]:
			# The pins may be passed on to another function of the class
			body = m.group(1)
			for called in re.findall(r"\b(\w+)\s*\(\s*offset\s*,\s*data", body):
				c = re.search(r"::%s\s*\([^)]*\)\s*\{(.*?)\n\}" % called, text, re.S)
				body += c.group(1) if c else ""
			di, clk, cs = (re.search(r"%s_write%s" % (line, bit), body) for line in ("di", "clk", "cs"))
			out = re.search(r"do_read\s*\(\s*\)\s*(?:<<\s*(\d+)|\?\s*(0x[0-9a-fA-F]+))", text)
			if di and clk and cs and out:
				return (port, int(di.group(1)), int(clk.group(1)), int(cs.group(1)),
				        int(out.group(1)) if out.group(1) else int(out.group(2), 16).bit_length() - 1)
			continue
		scl = re.search(r"write_scl" + bit, m.group(1))
		sda = re.search(r"write_sda" + bit, m.group(1))
		if scl and sda:
			return (port, int(sda.group(1)), int(scl.group(1)), 0, 0)
	return (2, 0, 1, 0, 0)


def board_entry(board, maps, base_maps, axes, banked):
	"""A board as its table entry: ROM window words, ROM mirrored, RAM start and words, EEPROM bytes,
	ADC channels something is wired to, those reading a stick's X and Y and those turned around, the chip's
	sprites, flags."""
	flags = []
	if board["pal"]:
		flags.append("PLUG_BOARD_PAL")
	if board["microwire"]:
		flags.append("PLUG_BOARD_MICROWIRE")
	rom, mirrored, ram, ram_words = 0x400000, True, 0, 0
	body = maps.get(board["map"], base_maps.get(board["map"])) if board["map"] else None
	if body is None:
		if board["map"]:
			flags.append("PLUG_BOARD_CUSTOM")
	else:
		rom = 0
		for line in body.split(";"):
			m = re.search(r"map\s*\(\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)\s*\)(.*)", line)
			if not m:
				continue
			start, end, rest = number(m.group(1)), number(m.group(2)), m.group(3)
			if re.search(r'\.rw\s*\(\s*"flash"', rest) and start == 0 and rom == 0:
				# a flash chip in place of the ROM: read as one, written with its commands
				rom, mirrored = end + 1, True
				flags.append("PLUG_BOARD_FLASH")
			elif re.search(r'\.rw\s*\(\s*FUNC\s*\(\s*\w+::read_bypass\b', rest) and start == 0 and rom == 0:
				# the flash read as a plain ROM, its writes dropped
				rom, mirrored = end + 1, True
			elif banked and re.search(r'\.r\s*\(\s*FUNC\s*\(\s*\w+::\w*rom_r\b', rest) and start == 0 and rom == 0:
				# the ROM through the board's bank lines
				rom, mirrored = end + 1, True
			elif banked and 'bankr("upperbank")' in rest:
				rom = max(rom, end + 1)
			elif 'bankr("cartbank")' in rest and start == 0 and rom == 0:
				rom = end + 1
				mm = re.search(r"\.mirror\s*\(\s*(0x[0-9a-fA-F]+)\s*\)", rest)
				mirrored = bool(mm) or rom == 0x400000
			elif re.search(r'\.rom\s*\(\s*\)\s*\.\s*region\s*\(\s*"maincpu"\s*,\s*(0x[0-9a-fA-F]+)', rest) and rom == 0 and \
					number(re.search(r'region\s*\(\s*"maincpu"\s*,\s*(0x[0-9a-fA-F]+)', rest).group(1)) == start * 2:
				# the ROM at its own words, below which the chip's registers sit
				rom, mirrored = end + 1, False
			elif re.search(r"\.ram\s*\(\s*\)", rest) and ram_words and start == ram + ram_words:
				ram_words += end - start + 1
			elif re.search(r"\.ram\s*\(\s*\)", rest) and ram_words == 0:
				ram, ram_words = start, end - start + 1
				if 'share("nvram")' in rest and board["nvram"]:
					flags.append("PLUG_BOARD_RAM_SAVED")
			else:
				flags.append("PLUG_BOARD_CUSTOM")
		if rom == 0:
			flags.append("PLUG_BOARD_CUSTOM")
	return ((rom, mirrored, ram, ram_words, board["eeprom"], board["adc"]) + axes +
		(board["sprites"] or 256, tuple(sorted(set(flags)))))


# The boards whose port pins drive the ROM's address lines past its window (docs/notes/banks.md). Each line:
# its port, its pin (16 for one held high), the words it moves the ROM by (as a power of two), and how it
# behaves: U banks only the window's upper half, T turned around, H rests high where nothing drives it, F
# flips at each rising edge of its pin (starting high with H), K keeps its last driven level once the port
# stops driving it
def lines(port, *spec):
	return tuple(("ABC".index(port), pin, shift, how) for pin, shift, how in spec)


BANKS = {
	"spg2xx_pdc_game_state": lines("A", (0, 22, "H"), (1, 23, "H"), (2, 24, "H"), (8, 25, "H")),
	"spg2xx_pdc150t_game_state": lines("A", (0, 22, "H"), (1, 23, "H"), (2, 24, "H"), (8, 25, "H")),
	"spg2xx_pdc200_game_state": lines("A", (0, 22, "H"), (1, 23, "H"), (2, 24, "H"), (15, 25, "H")),
	"spg2xx_game_pballpup_state": lines("A", (12, 22, "")),
	"spg2xx_game_dreamlss_state": lines("A", (12, 22, "")),
	"spg2xx_game_prail_state": lines("B", (1, 22, ""), (0, 23, ""), (2, 24, ""), (3, 25, "")),
	"spg2xx_cybrtvfe_game_state": lines("B", (0, 22, ""), (1, 23, ""), (2, 24, "")),
	"spg2xx_vsplus_game_state": lines("B", (7, 22, "")),
	"spg2xx_lexiseal_game_state": lines("B", (7, 22, ""), (5, 23, "")),
	"wireless60_state": lines("B", (0, 22, ""), (1, 23, ""), (2, 24, ""), (3, 25, "")),
	"vii_state": lines("B", (7, 22, ""), (5, 23, "")),
	"spg2xx_game_mysprt_orig_state": lines("A", (10, 21, "H"), (11, 22, "H"), (9, 23, "TH")),
	"zone40_state": lines("A", (0, 17, ""), (1, 18, ""), (2, 19, ""), (3, 20, ""), (4, 21, ""), (5, 22, "H"),
		(6, 23, "H"), (7, 24, "H"), (13, 25, "FH")),
	"spg2xx_game_gssytts_state": lines("C", (0, 21, "UH"), (1, 22, "U")),
	"spg2xx_game_senwfit_state": lines("C", (0, 21, "UH"), (1, 22, "U"), (2, 23, "U")),
	"spg2xx_game_pdcj_state": lines("C", (16, 21, "U"), (11, 21, "U")),
	"spg2xx_game_mysprt_plus_state": lines("A", (10, 21, "L"), (11, 22, "LH"), (9, 23, "LTH")),
	"spg2xx_game_wiwi18_state": lines("B", (0, 22, "RTH"), (1, 23, "RTH")),
	"mywicodx_state": lines("A", (10, 23, "HK"), (11, 24, "HK")) + lines("C", (12, 21, "UK"), (11, 22, "UK")),
	"oplayer_100in1_state": lines("A", (10, 23, "H"), (11, 24, "H"), (9, 25, "H")) + lines("C", (12, 21, "U"), (11, 22, "U")),
	"denver_200in1_state": lines("A", (10, 23, ""), (11, 24, "H"), (9, 25, "H")) + lines("C", (12, 21, "U"), (11, 22, "U")),
	"spg2xx_game_marc101_state": lines("B", (0, 22, "RTH"), (1, 23, "RTH"), (12, 24, "RTH")),
	"spg2xx_game_marc250_state": lines("B", (0, 22, "RH"), (1, 23, "RH"), (12, 24, "RH"), (11, 25, "RH"), (2, 26, "RH")),
}
# The sets wired otherwise than their class. This one's ROM is twice the size it needs, and its second line drives two
# of the ROM's, which skips the half that isn't used
SET_BANKS = {
	"lx_jg7415": lines("B", (0, 22, ""), (1, 23, ""), (1, 24, ""), (2, 25, ""), (3, 26, "")),
}
NO_BANK = ()

# The V-Tac sets' serial ID chips (docs/notes/serial-id.md): the port each one's on (0-2)
SERIAL_IDS = {"tvsprt10": 1, "decathln": 1, "decathlna": 1, "itvphone": 2, "jouet": 2}

# The boards with a key chip on port A (docs/notes/key-chip.md)
KEY_CHIPS = {"foxsport", "inmotion", "lexifit", "wiwi18"}

# The MAME state classes whose boards have a sequence chip on port A (docs/notes/sequence-chip.md)
SEQUENCE_CHIPS = {"oplayer_100in1_state", "denver_200in1_state"}

# The boards that boot from SPI flash, whose inputs aren't in MAME: every pin rests high and a button pulls it low.
# Each button's place (up, down, left, right, A, B, X, Y, L, R, Start, Select) and its port and pin, found by pressing
# each pin in turn; with another port and pin after it, the button joins the two in a key matrix
SPI_BUTTONS = {
	"jspodred": {5: (4, 8, 4, 1), 6: (4, 8, 4, 2), 10: (2, 12)},
	"wildking": {5: (4, 8, 4, 1), 6: (4, 8, 4, 2), 10: (2, 11)},
	"bkrankp": {0: (0, 13), 1: (0, 12), 2: (0, 11), 3: (0, 10), 4: (1, 10), 5: (1, 11), 6: (0, 14), 7: (0, 15), 8: (1, 3)},
	"anpaneng": {2: (0, 8), 3: (0, 9), 10: (0, 10), 11: (0, 14)},
	"pokegach": {2: (1, 11), 3: (1, 12), 4: (1, 8), 5: (1, 9), 6: (1, 10)},
	"pokegac2": {0: (2, 7), 1: (2, 8), 2: (2, 9), 3: (2, 10), 4: (1, 8), 5: (1, 9), 6: (1, 10), 8: (1, 11), 9: (1, 12)},
	"pokegac2y": {0: (2, 7), 1: (2, 8), 2: (2, 9), 3: (2, 10), 4: (1, 8), 5: (1, 9), 6: (1, 10), 8: (1, 11), 9: (1, 12)},
	"prailpls": {0: (1, 12), 1: (1, 13), 2: (1, 10), 3: (1, 11), 4: (2, 10), 5: (2, 11), 6: (2, 5), 7: (2, 6), 8: (1, 14), 9: (1, 15)},
	"vmastspi": {0: (2, 9), 1: (2, 10), 4: (2, 8), 5: (2, 7), 6: (2, 6)},
}

# SPG2xx boards' save EEPROMs that MAME leaves out: bytes, the port and the bits of its data and clock
OWN_EEPROMS = {"ban_tam2": (2048, 0, 12, 11), "rad_jib": (256, 0, 11, 12)}
# GPL16250 boards' save EEPROMs, which MAME leaves out: bytes, and the pins of its data and clock as port * 16 + pin
GPL_EEPROMS = {
	"jak_sinv": (2048, 1, 2),
	"tomycar": (256, 0x33, 0x34),
	"beambox": (1024, 0, 1),
	"fpsport": (2048, 20, 21),
	"pokegac2": (2048, 38, 52),
	"pokegac2y": (2048, 38, 52),
}

# The ones whose programs stop at an EEPROM they didn't format, and how what they write themselves starts
FORMATTED = {"tomycar": (7, 0, 6, 0, 0, 0, 1, 0)}

# Other boards whose inputs MAME leaves blank, from what their programs test: what ports A, B and C rest at, and
# the buttons as above
HIGH = (0xFFFF,) * 3
OWN_BUTTONS = {
	# a flying game's five buttons, by what each does: select, back, the two triggers, which move through menus, and pause
	"jak_swcl": (HIGH, {4: (0, 5), 5: (0, 3), 8: (0, 4), 9: (0, 14), 10: (0, 15)}),
	# the motion games with a D-pad: on port A's pins 8 to 11, then A and B, which some have the other way round, and the menu
	**dict.fromkeys(("jak_s500", "jak_smwm"), (HIGH, {0: (0, 8), 1: (0, 9), 2: (0, 10), 3: (0, 11), 4: (0, 13), 5: (0, 12), 10: (0, 15)})),
	**dict.fromkeys(("jak_totm", "jak_pf", "jak_prft", "jak_tink"), (HIGH, {0: (0, 8), 1: (0, 9), 2: (0, 10), 3: (0, 11), 4: (0, 12), 5: (0, 13), 10: (0, 15)})),
	# the 220-in-1 handhelds' directions on port C and their three buttons on port D
	**dict.fromkeys(("beijuehh", "bornk220", "bornkidh"), ((0, 0, 0xEFFF), {0: (2, 5), 1: (2, 6), 2: (2, 7), 3: (2, 8), 4: (3, 1), 5: (3, 2), 10: (3, 3)})),
	# a quiz's keypad, scanned by port A: the answers in its second column, the lifelines and walking away in its first
	"comil": (HIGH, {4: (1, 0, 0, 1), 5: (1, 1, 0, 1), 6: (1, 2, 0, 1), 7: (1, 3, 0, 1), 8: (1, 0, 0, 0), 9: (1, 1, 0, 0), 10: (1, 2, 0, 0), 11: (1, 3, 0, 0)}),
	# the sudoku units' port B, whose arrows are on a chip, and the quiz units' first handset with the two shared buttons
	# (docs/notes/elan.md, 5.4)
	**dict.fromkeys(("sudelan", "sudelan3"), (HIGH, {4: (1, 6), 5: (1, 7), 6: (1, 2), 7: (1, 3), 8: (1, 4), 9: (1, 5), 10: (1, 0), 11: (1, 1)})),
	**dict.fromkeys(("pvmil8", "pvmilfin"), ((0, 0xFFFF, 0xFFFF), {4: (0, 0), 5: (0, 1), 6: (0, 2), 7: (0, 3), 10: (2, 4), 11: (2, 5)})),
	"ban_tam2": (HIGH, {0: (2, 1), 1: (2, 0), 4: (0, 0), 5: (0, 1), 6: (0, 2), 7: (0, 4), 8: (0, 5), 9: (0, 6)}),
	"dinothun": (HIGH, {0: (0, 4), 1: (0, 5), 2: (0, 6), 3: (0, 7), 4: (0, 1), 5: (0, 2), 6: (0, 3), 11: (0, 0)}),
	"genitvp": (HIGH, {}),
	"vtechtvssp": (HIGH, {}),
	"vtechtvsgr": (HIGH, {}),
	# the drawing boards: the pen or its button, then mix, eraser, waste bin and menu; the colours and tools are in KEYS.
	# This one's mixer pulls a pin of its own up.
	"lexiart": ((0xFEFF, 0xFFFF, 0x7FFF), {0: (0, 0), 1: (0, 1), 2: (0, 2), 3: (0, 3), 4: (0, 6), 5: (0, 4), 6: (0, 5), 7: (0, 7), 8: (2, 15), 9: (2, 2, 2, 9), 10: (2, 0, 2, 10), 11: (2, 1, 2, 10)}),
	"lexibds": (HIGH, {0: (0, 0), 1: (0, 1), 2: (0, 2), 3: (0, 3), 4: (0, 6), 5: (0, 4), 6: (0, 5), 7: (0, 7), 8: (2, 2, 2, 6), 9: (2, 8, 2, 15), 10: (2, 9, 2, 15), 11: (2, 10, 2, 13)}),
	"wfart": (HIGH, {4: (0, 6), 6: (0, 5), 8: (2, 2, 2, 6), 9: (0, 0, 0, 13), 10: (0, 0, 0, 14), 11: (0, 2, 0, 15)}),
	"wfcentro": (HIGH, {4: (0, 6), 6: (0, 5), 8: (2, 2, 2, 6), 9: (0, 0, 0, 13), 10: (0, 0, 0, 14), 11: (0, 2, 0, 15)}),
	# the slot machine console: left, down and right stop the reels, A spins them (and moves on in menus), B bets, Start
	# picks and pauses, Select is a medal. The spin button and the medal slot are high at rest, by every cartridge's program
	"gcslottv": ((0x0020, 0x0001, 0), {1: (0, 1), 2: (0, 0), 3: (0, 2), 4: (0, 5), 5: (0, 7), 10: (0, 3), 11: (1, 0)}),
	# its toys are on L and R (gpl.c's figureFrame)
	"beambox": ((0xFFFF, 0xFFFF, 0xFEFF), {0: (0, 11), 1: (0, 12), 2: (0, 8), 3: (0, 10), 4: (0, 13)}),
	# the capsule toy's OK button beside the dial, and the driving set's five buttons and the mat's ten pads,
	# from the code that reads them; which is which is a guess
	"pokegach": ((0xFFFF, 0xE0FF, 0xFFFF), {4: (1, 8)}),
	"anpanbd": (HIGH, {2: (0, 8), 3: (0, 9), 4: (0, 10), 5: (0, 11), 10: (0, 12)}),
	"anpanm15": ((0, 0xFFFF, 0xFFFF), {k: (0, k) for k in range(10)}),
	"pocketmr": ((0, 0x1A00, 0), {8: (1, 11), 9: (1, 12), 11: (1, 9)}),
	"fpsport": ((0, 0x0003, 0), {0: (4, 0), 1: (4, 1), 2: (4, 2), 3: (4, 3), 4: (4, 4), 5: (4, 7), 6: (4, 8), 7: (4, 9)}),
	# the arrows, the mouse's button, and on the keyboard its three menu keys, the decide key and three more the games test
	"anpantv": ((0x00FF, 0xFFFF, 0xFFFF), {0: (0, 3), 1: (0, 2), 2: (0, 0), 3: (0, 1), 4: (0, 12), 5: (1, 7, 2, 8), 6: (1, 6, 2, 5), 7: (1, 6, 2, 4), 8: (1, 6, 2, 3), 9: (1, 1, 2, 8), 10: (1, 6, 2, 1), 11: (1, 5, 2, 2)}),
	"wiii3spt": (HIGH, {0: (0, 14), 1: (0, 13), 2: (0, 12), 3: (0, 11), 4: (0, 7), 5: (0, 10), 6: (0, 9), 7: (0, 8)}),
	"jouet": (HIGH, {0: (0, 4), 1: (0, 1), 2: (0, 2), 3: (0, 3), 4: (0, 0), 5: (0, 5)}),
	"rad_jib": (HIGH, {10: (0, 1), 11: (0, 2)}),
	"tvtchsw": ((0, 0, 0xF7FF), {4: (2, 11)}),
	"tvtchspd": ((0, 0, 0xF7FF), {4: (2, 11)}),
	"tvtchsb": ((0, 0, 0xF7FF), {4: (2, 11)}),
	"jak_sinv": (HIGH, {0: (0, 5), 1: (0, 6), 2: (0, 7), 3: (0, 8), 4: (0, 9), 5: (0, 10), 11: (0, 11)}),
	# a gun with two fire buttons that do the same, and one on its back
	"jak_tsm": ((0xFFF8, 0xFFFF, 0xFFFF), {4: (0, 0), 5: (0, 1), 10: (0, 2)}),
	# the exercise bike: its small stick, the two buttons on the right and the two below on the face buttons, the last on Start
	"smartcyc": ((0xFFFF, 0xFFBF, 0xFFFF), {0: (0, 7), 1: (0, 8), 2: (0, 9), 3: (0, 10), 4: (0, 15), 5: (0, 13), 6: (0, 14), 7: (0, 12), 10: (0, 11)}),
	# the storybook: the page arrows on left and right, its four colours from the top, its menu button and the one that
	# reads the page. Up and down turn its wheel and L and R slide its switch (spg2xx.c's wheelTurned and switchSlid)
	"telestry": ((0x609F, 0xFFFF, 0xFFFF), {2: (0, 15), 3: (0, 12), 4: (0, 8), 5: (0, 9), 6: (0, 10), 7: (0, 11), 10: (0, 5), 11: (0, 6)}),
	"tomycar": (HIGH, {2: (2, 8), 3: (2, 9), 4: (2, 11), 5: (2, 10), 6: (2, 6), 7: (2, 7), 8: (2, 5)}),
	"wrlshunt": ((0x0001, 0x00FF, 0), {0: (1, 0), 1: (1, 1), 2: (1, 2), 3: (1, 3), 4: (1, 4), 5: (1, 5), 6: (1, 6), 7: (1, 7)}),
}

# SPG2xx boards with a key grid, by MAME's name for their ports: the buttons on it as the pin on port A a key reads on
# and the pin on port B that has to be low. The rest are in KEYS
GRIDS = {
	"doraglobe": {0: (0, 5), 1: (3, 5), 2: (1, 5), 3: (2, 5), 4: (2, 2), 5: (3, 2), 6: (2, 3), 7: (2, 1), 8: (3, 4), 9: (3, 1), 10: (3, 3)},
	"doraphone": {4: (1, 4), 5: (1, 5), 6: (2, 5), 7: (1, 6), 8: (0, 6), 9: (2, 6), 11: (3, 6)},
}
GRIDS["doraphonep"] = GRIDS["doraphone"]

# The ones whose buttons drive their pins high instead: what ports A, B and C rest at
SPI_RESTING = {
	"pokegach": (0xFFFF, 0xE0FF, 0xFFFF),
	"pokegac2": (0xFFFF, 0xE0FF, 0xF87F),
	"pokegac2y": (0xFFFF, 0xE0FF, 0xF87F),
}

# The touch panels among them: the port and pins of their columns left to right and rows top to bottom, as the
# picture has them
TOUCH_PANELS = {
	"jspodred": ((4, (10, 7, 6, 9)), (4, (2, 1, 0))),
	"wildking": ((4, (10, 7, 6, 9)), (4, (2, 1, 0))),
	"anpaneng": ((2, (5, 6, 7, 8, 9, 10, 11, 12)), (1, (10, 11, 12, 13, 14, 15))),
}

# And the ones with an accelerometer on port B
TILTED = {"vmastspi"}

# The ones with a camera on the sensor port, and the port and pin of its two-wire bus's data and clock
CAMERAS = {"wlsair60": ((1, 5), (1, 6)), "pocketmr": ((1, 13), (1, 12))}

# The ones whose buttons come from a remote's receiver on port A, which has the clock in it too: the pins of its
# bus's data and clock, and the bits of its byte that are up, down, left, right, A and B
RECEIVERS = {"mgtfit": ((15, 14), (0x20, 0x10, 0x08, 0x04, 0x40, 0x80))}

# The ones with a wireless chip on port A, for a gun that reports by radio
RADIOS = {"wrlshunt"}

# The ones with a remote's radio on the SPI controller, whose seven buttons come first, and then two on the console:
# the one that pairs a remote and the one that leaves a game
REMOTES = {"kiugames"}

# And the one whose radio is another kind (gpl.c's wave functions), with eight buttons
WAVE_REMOTES = {"jak_umdf"}
# A handle with a motion sensor on the SPI port, and its buttons on the ports
MOTION_HANDLES = {"jak_swcl", "jak_s500", "jak_smwm", "jak_totm", "jak_pf", "jak_prft", "jak_tink"}
# Where up on the stick leans it forward, not back
MOTION_FORWARD = {"jak_totm"}

# And the ones with a receiver on port B's pin 8, which passes on a code: the code's bit for each button.
# The two that move between the shapes, then the triangle, the square and the circle
CODE_REMOTES = dict.fromkeys(("vbaby", "tiviboo"), {2: 10, 3: 6, 4: 5, 5: 7, 6: 8})

# And the ones with a guard chip on port A: it answers pins 1 and 2 falling with pulses on pin 3
GUARDED = {"wlsair60"}

# The ones with a dial
DIALS = {"pokegach"}

# And the 220-in-1 handhelds, whose guard chips are on port C: which of gpl.c's
GUARDS_C = {"beijuehh": 3, "bornk220": 2, "bornkidh": 2}

# And the ones whose vblank handler waits for the frame-end interrupt, or clears it with its own
FRAME_END_WAITERS = {"anpanbd", "anpanm15"} | MOTION_HANDLES

# Pins a set's board holds low where MAME's ports rest them high: the port (0-2) and pins. A wireless
# receiver's data-ready line reads low with nothing to pass on; a USB cable's sense line reads low with
# no cable (the program goes into its USB mode when it reads high), and a self-test or factory test
# switch low when off.
RESTING_LOW = {"ablkickb": (1, 0x0020), "abltenni": (1, 0x0020), "wlsair60": (0, 0x0081),
               "vbaby": (2, 0x0800), "tiviboo": (2, 0x0800), "beambox": (2, 0x0100),
               "mgtfit": (1, 0x0100), "kiugames": (0, 0xC009)}

# And high where the ports, not described yet, rest them low: this console's USB sense line is low with a cable
RESTING_HIGH = {"mobigo": (2, 0x0800), "mobigo2": (2, 0x0800), "mobigos": (2, 0x0800), "mobigof": (2, 0x0800)}

# Light gun sets whose buttons MAME doesn't describe (it gives them another set's ports): three buttons on
# port A's bits 1, 0 and 2, read high when pressed (the trigger first), as Plug's A, B and X
GUN_BUTTONS = {"jak_duck", "jak_swc", "jak_wdbg", "jak_wdzh"}

# The MAME state classes whose boards have a device on the I2C block that reads back what was written (its
# kind isn't known), taken as memory of this many bytes
I2C_REGISTERS = {"tvgogo_state": 256}

# The MAME state classes whose boards have a reply chip and a keyboard on port C (docs/notes/reply-chip.md,
# docs/notes/keyboard.md)
REPLY_CHIPS = {"spg2xx_game_ordentv_state"}

# The MAME state classes whose boards have controllers on port A and the UART
# (docs/notes/poker-controllers.md)
CONTROLLER_CHIPS = {"sentx6p_state"}

# The input ports of units whose pads come through a receiver, one button at a time on port A, and of the one whose
# remote is on the UART (docs/notes/remotes.md)
SHIFTED_PADS = {"wirels60"}

# And the guitar whose buttons come the same way, in another order
STRUMMED = {"shredmjr"}
UART_REMOTES = {"vii"}

# The ones with a mouse on port A (docs/notes/keyboard.md)
MICE = {"anpantv"}

# The boards whose buttons sit behind a check chip (docs/notes/check-chip.md)
CHECK_CHIPS = {"wiii3spt"}

# The ones with a camera (docs/notes/camera.md)
MOTION_CAMERAS = {"tiktokmm"}

# The ones that hear spoken words (docs/notes/voice.md)
VOICES = {"rad_jib"}

# The ones with a pen on a resistive touch panel (docs/notes/pen-panel.md): what the ADC reads at the picture's left,
# right, top and bottom edges, and whether port B pin 2 makes channel 0 tell if the pen is down
PENS = {
	"pdcm2": (2368, 62912, 59840, 4224, 0, 1),
	"banpear": (7374, 54114, 53526, 7162, 0),
	"banaquap": (5426, 54206, 55263, 4033, 0),
	"froz2dct": (4725, 60391, 9448, 57680, 0),
	"tmydistb": (5189, 60855, 7696, 57672, 0),
	"anpncp17": (3968, 63000, 7083, 58293, 0),
	"dmnslayg": (3974, 61385, 10145, 57281, 0),
	"anpntb18": (2992, 62504, 8256, 61436, 0),
	"doraet17": (4161, 61799, 5009, 61444, 0),
	"neopad": (448 << 4, 3363 << 4, 2703 << 4, 458 << 4, 0, 1),   # X on channel 1, Y on 0
	"jouet": (1232, 2638, 1280, 2651, 0),
	"pokepeac": (152 << 6, 875 << 6, 326 << 6, 769 << 6, 0),   # (each unit's own limits, from its flash)
	"rotom2": (65 << 8, 226 << 8, 232 << 8, 60 << 8, 1),   # upside down
	"lexiart": (36, 932, 0, 960, 1),
	"lexibds": (44, 924, 46, 886, 1),
	"wfart": (176, 3696, 184, 3544, 1),
	"wfcentro": (176, 3696, 184, 3544, 1),
}

# The GeneralPlus ARM boards' keys, found by turning each pin round in turn: the button's letter and the pin
def pins(mouse=0, chip=0, typing=0, **on):
	order = ("up", "down", "left", "right", "a", "b", "x", "y", "l", "r", "start", "select")
	number = lambda pin: (ord(pin[0]) - 65) * 16 + int(pin[1:]) + 1 if pin else 0
	grid = [on.get(k, "").partition("/") for k in order]   # (in a key grid, the pin it reads on and the one across)
	return tuple(number(g[0]) for g in grid) + tuple(number(g[2]) for g in grid) + (mouse, chip, typing)

# A laptop's keyboard, in plug.h's order of keys: the letters, the digits, - ^ @ ] ; : , . / ro, space, shift, erase, enter
# and Home. The letters, digits and kana come from the tables in its program
TYPING = [("I8/I4 I11/I7 I10/I6 I9/I5 I9/I3 I10/I5 I11/I4 I11/I5 I12/I2 I12/I5 I12/I4 I13/I4 I12/I6 I11/I6 I13/I2 I14/I3 I8/I3 I10/I3 "
	"I9/I4 I10/I4 I12/I3 I10/I7 I9/I2 I9/I6 I11/I3 I8/I6 I14/I1 I8/I2 I8/I1 I9/I1 I10/I1 I10/I2 I11/I2 I11/I1 I12/I1 I13/I1 "
	"I14/I2 I15/I2 I14/I4 I15/I5 I13/I3 I14/I5 I12/I7 I13/I5 I13/I6 I14/I6 I11/I23 I8/I23 I15/I3 I15/I4 I8/I0 I8/I5 I15/I6").split()]

UPRIGHT = pins(a="F10")
LAPTOP = pins(1, a="F3")
KEYBOARD = pins(5, 1, a="I15/I4", x="I15/I5", y="I15/I6")   # (port I is the pin expander's pins; the click is a key)
SUMI = pins(3, 3, a="C10", b="C2", l="B11", r="B12")
TABLET = pins(a="C5")   # (the pen on the panel)
JAKKS = pins(a="A10", b="A11")
PINS = {
	"smatomo": pins(0, 6),
	"disbestf": pins(0, 7, 1, up="I10/I23", down="I13/I23", left="I9/I23", right="I12/I23", a="I15/I4", b="I15/I3", l="I13/I7", r="I14/I7", start="I8/I0", select="I8/I5"),
	"jpad": pins(0, 4), "jpaddp": pins(0, 4, start="G6"), "segcarsh": pins(0, 4, start="G6"), "segdis16": pins(0, 5, start="I21", select="I15"), "spicanot": pins(0, 5),
	"banpear": UPRIGHT, "banaquap": UPRIGHT,
	"bananlap": LAPTOP, "bananlapa": LAPTOP, "bandplap": LAPTOP, "bandslap": LAPTOP, "bandolap": pins(1, a="B11/G6"), "pocketmp": pins(2, 2, up="I1/I15", down="I3/I15", left="I0/I15", right="I4/I15"),
	"displpc": KEYBOARD, "chiikpc": KEYBOARD, "doralpc": KEYBOARD, "saikyopc": KEYBOARD,
	"sumikpc": SUMI, "sumikpcp": SUMI, "sumipc21": pins(4, 3, a="C10", l="C1", r="C2"), "dinopc": pins(3, 3, a="C10", b="C2"),
	"froz2dct": pins(a="F8"), "dmnslayg": pins(a="F8"),
	"anpncp17": TABLET, "anpntb18": TABLET, "doraet17": TABLET, "tmydistb": TABLET,
	"jak_dchp": JAKKS, "jak_ddhp": JAKKS, "jak_prhp": JAKKS, "jak_tmnthp": JAKKS, "jak_swbstrik": pins(a="A11", b="A12"),
	"anpanm19": pins(a="A8", b="A9", x="A10", y="A11"), "anp2020t": pins(a="G5"),
	"kidizmp": pins(up="A15/A8", down="A14/A8", left="A15/A10", right="A14/A10", a="A13/A8",
		b="A12/A8", x="A12/A10", y="A14/A11", l="A12/A9", r="A13/A9", start="A13/A10", select="A15/A9"),   # (x the shutter, y effects, start the menu; A14/A9 does something unknown)
	"fairicam": pins(up="D11/C7", down="D12/C7", left="D13/C7", right="D11/C8", a="D12/C8", b="D13/C8", x="D11/C9", y="D12/C9", l="D13/C9", start="C10", select="D8"),
	"arcadege": pins(x="E2", y="E3", select="H5"),   # (volume and menu; the rest are on the lock chip)
	"pdcm2": pins(up="D13", down="D10", left="D11", right="D8", b="D2", x="D7", y="D1", l="D9", r="D0", start="D6", select="D5"),   # (its own A is on B, as a press of A touches; D3 and D4 are the volume, and D12 does nothing alone)
	"airobo": pins(up="B10", down="B11", left="B9", right="B8", a="B8", b="B9", x="B12", select="F8"),   # (right goes on and left goes back; B12 is the touch sensor on the robot and F8 the power key)
	"zippity": pins(a="A6"), "zippityuk": pins(a="A6"),
}
PIN_ORDER = sorted(set(PINS.values()))

PEN_ORDER = sorted(set(PENS.values()))

# A cordless keyboard and its mouse (docs/notes/keyboard.md)
DESKS = {"genitvp", "vtechtvssp", "vtechtvsgr"}

# A key grid's other keys, by set or MAME's name for its ports: the buttons while L2 is held and then while R2 is, in
# the order up, down, left, right, A, B, X, Y, L, R, Start, Select, as (port, pin, across port, across pin)
CONTINENTS = {0: (0, 0, 1, 2), 1: (0, 1, 1, 3), 2: (0, 1, 1, 1), 3: (0, 0, 1, 1), 4: (0, 0, 1, 3), 5: (0, 0, 1, 4), 6: (0, 1, 1, 2)}
# 1 to 9, 0, Repeat and Help
NUMBER_PAD = {i: (0, i // 3, 1, 1 + i % 3) for i in range(9)}
NUMBER_PAD.update({9: (0, 3, 1, 2), 10: (0, 3, 1, 1), 11: (0, 3, 1, 3)})
# The drawing boards' other keys. With L2 the colours: red, blue, yellow, green, black, white, brown, pink, purple or
# light pink, clear, and one board's grey. With R2 the tools: pencil, marker, double pencil or neon, soft-tip pen or lipstick, spray, circle,
# triangle or hearts, stamp, paint, camera, background, and a frame.
def board_keys(port, colours, tools, tool_port=2):
	keys = {i: (port, pin, port, across) for i, (pin, across) in enumerate(colours)}
	keys.update({12 + i: (tool_port, *k[:1], tool_port, k[1]) for i, k in enumerate(tools) if k})
	return keys
# (what its 3, 6 is isn't known, its double pencil's place is a brush, its stamps' a list of them, and its frame's a scene)
STUDIO_KEYS = board_keys(2, [(1, 4), (3, 4), (3, 5), (1, 6), (2, 4), (2, 5), (1, 5), (0, 5), (0, 4), (3, 6), (0, 6)],
	[(3, 12), (3, 14), (3, 15), (3, 13), (2, 12), (2, 13), (2, 14), (1, 12), (1, 13), (1, 14), (1, 15), (0, 12)], 0)
DRAWING_KEYS = board_keys(2, [(1, 4), (3, 4), (3, 5), (1, 6), (2, 4), (2, 5), (1, 5), (0, 4), (0, 5), (0, 6)],
	[(7, 12), (9, 12), (8, 12), (10, 12), (7, 13), (8, 13), (9, 13), (7, 14), (8, 14), (9, 14), (10, 14), (7, 15)])
TURNING_KEYS = board_keys(2, [(0, 5), (1, 5), (2, 5), (2, 4), (3, 5), (3, 4), (1, 4), (1, 6), (0, 4), (0, 6)],
	[(0, 8), (1, 7), (0, 7), (1, 8), (2, 8), (3, 8), (3, 7), (0, 9), (3, 9), (1, 9), (2, 7)])
KEYS = {"doraglobe": CONTINENTS, "doraphone": NUMBER_PAD, "doraphonep": NUMBER_PAD, "wfart": STUDIO_KEYS, "wfcentro": STUDIO_KEYS, "lexibds": DRAWING_KEYS, "lexiart": TURNING_KEYS}
KEY_ORDER = [CONTINENTS, NUMBER_PAD, STUDIO_KEYS, DRAWING_KEYS, TURNING_KEYS]

# RAM MAME gives no board of this set's: where it is and its words. The studio's drawings are bitmaps of 160 words a line
# there, as in the other one by the same maker
OWN_RAMS = {"lexibds": (0x3F0000, 0x8000)}

# The MAME state classes whose boards have a touch panel on the SPI port (docs/notes/touch-panel.md)
TOUCH_CHIPS = {"jakks_tvtouch_state"}

# The GeneralPlus ARM boards with a clock chip of their own (a PCF8563 by its address and registers) and no
# crystal for the clock inside: their programs move the system tick from that clock to a timer, and only start
# if it never ran before that. One board has the bus's two lines the other way round (2048)
CLOCK_CHIPS = {"pokepeac": 1024 + 2048, "rotom2": 1024}
# Those that try an SD card for minutes before they start, and get a blank one
CARDS = {"jpad", "jpaddp", "segcarsh", "segdis16", "smatomo"}
# Those whose program asks a lock chip at its start
LOCKED = {"arcadege"}
# Those whose panel tells of each frame on an interrupt pin
FRAME_PULSES = {"kidizmp"}
# Those with a camera (an OV2643; pdcm2's chip isn't known, and its program doesn't mind getting no answer)
LENSES = {"kidizmp", "pdcm2"}
# And with one on two lines of its own (a GC6153)
LENSES_BESIDE = {"airobo"}
# Those that measure a rechargeable cell and switch off when it's empty
CELLS = {"banpear"}
# Those held upright with the picture turned the other way
ON_THE_OTHER = {"banpear", "banaquap"}
# Those held upright whose screen is mounted on its side
ON_THEIR_SIDE = {"anpncp17", "jpad", "jpaddp", "segcarsh", "segdis16", "smatomo"}

# Boards where an edge on one pin starts square waves on others (docs/notes/pulse.md), by set or MAME
# state class: the port (0-2), the starting pin, 1 if it starts on a falling edge, then each wave's pin and
# half period in milliseconds (a second wave's 0 for none)
PULSES = {
	"ddr33v": (0, 14, 0, 13, 26, 0, 0),
	"spg2xx_game_marc101_state": (0, 10, 1, 13, 26, 0, 0),
	"spg2xx_game_guitrbus_state": (1, 1, 1, 3, 26, 0, 0),
	"spg2xx_game_ddmsup_state": (0, 14, 0, 13, 214, 0, 0),
	"spg2xx_game_marc250_state": (0, 12, 1, 14, 68, 13, 127),
}
PULSE_ORDER = sorted(set(PULSES.values()))

# The inits that undo a board's crossed ROM lines, and the scramble in src/scramble.c each one is
SCRAMBLES = {
	"init_zeus": 1, "init_cybrtvfe": 1, "init_ablkickb": 2, "init_vsplus": 2, "init_mysprtcp": 2, "init_pdc150t": 3,
	"init_pdc40t": 4, "init_taikeegr": 5, "init_reactmd": 6, "init_zone40": 7, "init_mgt20in1": 8, "init_m505neo": 3, "init_cdlyoko": 9,
	"init_senwfit": 10, "init_gameu": 11, "init_gameu50": 11, "init_gameu108": 11,
}


# The software lists whose cartridges take over the program ROM, and the I2C EEPROM a slot type carries
# (bytes). A cartridge listed with no EEPROM saves to the host's, as its games expect one.
CART_LISTS = ("jakks_gamekey_", "vii", "smarttv_cart", "telestory_cart", "icanguit", "icanpian", "tvgogo",
	"smartcycle_cart")
CART_EEPROMS = {"rom_24lc04": 512}

# A speech decoder on the serial interface (docs/notes/speech-chip.md)
SPEECH_CHIPS = {"telestry"}

# An exercise bike: its handlebar, pedals and the chip that tells of them (docs/notes/bike.md)
BIKES = {"smartcyc"}

# XaviX, MobiGo and Didj cartridges sit beside the console's own ROM, so a cartridge set loads its host's files as well.
# A list several consoles share picks each cartridge's host by its compatibility, matched to the filter
# each console's machine configuration sets on the list. The EEPROMs a cartridge carries (bytes).
XAVIX_CART_LISTS = ("ekara_cart", "evio", "gcslottv", "hikara", "takara_daigunder_dx_cart", "mobigo_cart",
	"leapfrog_didj_cart", "sega_beena_cart", "carbeena_cart")
# Lists in a file by another name
CART_FILES = {"carbeena_cart": "carbeena"}
# Those dumped with each halfword turned round
SWAPPED_LISTS = {"sega_beena_cart": ("load16_word_swap",)}
# Sets whose programs show another wiring than their machine configuration: this one's EEPROM is on extra port 1
OWN_MACHINES = {"ndpbj": "superxavix_i2c_jmat"}

XAVIX_CART_EEPROMS = {"rom_24c08_epitch": 1024, "rom_24lc02": 256, "rom_24lc02_gc0010": 256, "rom_24lc04": 512,
	"rom_24lc08_evio": 1024}


def cart_steps(entry, swapped=()):
	"""A software list entry's cartridge as steps into the cart region."""
	area = entry.find("part/dataarea[@name='rom']")
	steps = [["PLUG_STEP_REGION", tag_index("cart"), 0, 0, 0, int(area.get("size"), 0), 1, 0, []]]
	first = None
	for rom in area.findall("rom"):
		offset, size = int(rom.get("offset", "0"), 0), int(rom.get("size"), 0)
		if rom.get("loadflag") == "reload":
			steps.append(["PLUG_STEP_RELOAD", steps[first][1], steps[first][2], steps[first][3], offset, size, 1, 0, []])
		else:
			first = len(steps)
			swap = rom.get("loadflag") in swapped
			steps.append(["PLUG_STEP_LOAD", steps[0][1], crc(rom.get("name")), int(rom.get("crc"), 16), offset, size, 2 if swap else 1, 0,
				["PLUG_ROM_SWAP"] if swap else [], size])
	return steps


# Sets MAME lists with another chip's: the boot header and the code of this one are the GPL16250's
MOVED = {"pocketmr": ("PLUG_FAMILY_GPL16250", "_nand_2048_128")}


def family_of(path):
	base = os.path.basename(path)
	for prefix, family in FAMILIES:
		if base.startswith(prefix):
			return family
	return "PLUG_FAMILY_OTHER"


def main():
	if len(sys.argv) != 3:
		sys.exit("usage: tools/mksets.py MAME_SOURCE src")
	root = os.path.join(sys.argv[1], "src/mame")
	files = sorted(glob.glob(os.path.join(root, "tvgames/*.cpp"))) + [os.path.join(root, "nintendo/vt1682.cpp"), os.path.join(root, "sega/sega_beena.cpp")]
	all_steps, sets, port_table, board_table = [], [], [], []
	hosts = {}  # a cartridge list: the first set taking it, and its board
	xavix_hosts = {}  # a XaviX cartridge list and filter: the first set taking it (a parent if one does), its board and steps
	base_text = strip_comments(open(os.path.join(root, "tvgames/spg2xx.cpp"), encoding="utf-8", errors="replace").read())
	base_configs, base_maps = config_bodies(base_text)
	for path in files:
		text = strip_comments(open(path, encoding="utf-8", errors="replace").read())
		for macro, body in re.findall(r"#define (ROM_\w+)[ \t]*\\\n((?:.*\\\n)*.*\n)", text):   # files several sets share
			if macro in ("ROM_9H0_0008",):
				text = re.sub(r"(?m)^\s*%s\s*$" % macro, lambda _: body.replace("\\\n", "\n"), text)
		roms = {m.group(1): m.group(2) for m in re.finditer(r"ROM_START\(\s*(\w+)\s*\)(.*?)ROM_END", text, re.S)}
		blocks = port_blocks(text)
		configs, maps = config_bodies(text)
		own = os.path.basename(path).startswith("spg2xx") or os.path.basename(path) == "spg110.cpp"
		for name, parent, machine, ports, cls, init, flags in entries(text, os.path.basename(path)):
			entry = ports_entry(resolve_ports(blocks, ports)) if ports in blocks else ((0, 0, 0), (0, 0, 0), ((0xFF, 0),) * 12)
			if name in RESTING_LOW:
				port, pins = RESTING_LOW[name]
				entry = (tuple(v & ~pins if i == port else v for i, v in enumerate(entry[0])),
				         tuple(v | pins if i == port else v for i, v in enumerate(entry[1]))) + entry[2:]
			if name in RESTING_HIGH:
				port, pins = RESTING_HIGH[name]
				entry = (tuple(v | pins if i == port else v for i, v in enumerate(entry[0])),) + entry[1:]
			if "_gpspispi" in machine:
				buttons = [(0xFF, 0)] * 12
				rows = [0] * 12
				for b, (port, pin, *row) in SPI_BUTTONS.get(name, {}).items():
					buttons[b] = (port, 1 << pin)
					if row:
						rows[b] = 1 + row[0] * 16 + row[1]
				sides = [tuple(1 + port * 16 + pin for pin in pins) for port, pins in TOUCH_PANELS.get(name, ())]
				entry = (SPI_RESTING.get(name, (0xFFFF,) * 3), (0xFFFF,) * 3, tuple(buttons)) + ((tuple(rows), *(sides or [(0,), (0,)]), (int(name in TILTED), 0, 0, 0)),)
			if ports in GRIDS:
				buttons = [(0xFF, 0) if i in range(4, 12) and i != 10 or ports == "doraglobe" else v for i, v in enumerate(entry[2])]
				rows = [0] * 12
				for b, (pin, row) in GRIDS[ports].items():
					buttons[b] = (0, 1 << pin)
					rows[b] = 1 + 16 + row
				if ports != "doraglobe":
					buttons[10] = (0, 0x0080)  # lifts the handset
				entry = ((entry[0][0] | 0xF,) + entry[0][1:], (entry[1][0] | 0xF,) + entry[1][1:], tuple(buttons)) + ((tuple(rows), (0,), (0,), (0, 0, 0, 0)),)
			if name in OWN_BUTTONS:
				resting, places = OWN_BUTTONS[name]
				buttons, rows = [(0xFF, 0)] * 12, [0] * 12
				for b, (port, pin, *across) in places.items():
					buttons[b] = (port, 1 << pin)
					if across:
						rows[b] = 1 + across[0] * 16 + across[1]
				entry = (resting, (0xFFFF,) * 3, tuple(buttons)) + (((tuple(rows), (0,), (0,), (0, 0, 0, 0)),) if any(rows) else ())
			if name in GUN_BUTTONS:
				buttons = list(entry[2])
				buttons[4:7] = [(0, 0x0002), (0, 0x0001), (0, 0x0004)]
				entry = ((entry[0][0] & ~7,) + entry[0][1:], (entry[1][0] | 7,) + entry[1][1:], tuple(buttons))
			if name in CAMERAS:
				entry = entry[:3] + (((0,) * 12, (0,), (0,), (0, *(1 + port * 16 + pin for port, pin in CAMERAS[name]), int(name in GUARDED))),)
			if name in DIALS:
				entry = entry[:3] + (((0,) * 12, (0,), (0,), (0, 0, 0, 0), (0,), (0,), False, 0, True),)
			if name in GUARDS_C:
				entry = entry[:3] + (((0,) * 12, (0,), (0,), (0, 0, 0, GUARDS_C[name])),)
			if name in FORMATTED:
				entry = entry[:3] + (((0,) * 12, (0,), (0,), (0, 0, 0, 0), FORMATTED[name]),)
			if name in RECEIVERS:
				pins, bits = RECEIVERS[name]
				entry = (entry[0], entry[1], tuple([(3, bit) for bit in bits] + [(0xFF, 0)] * 6),
				         ((0,) * 12, (0,), (0,), (0, 0, 0, 0), (0,), tuple(1 + pin for pin in pins)))
			if name in RADIOS:
				entry = (entry[0], entry[1], ((0xFF, 0),) * 4 + ((3, 1), (3, 2), (3, 4), (3, 8), (3, 16)) + ((0xFF, 0),) * 3,
				         ((0,) * 12, (0,), (0,), (0, 0, 0, 0), (0,), (0,), True))
			if name in REMOTES:
				entry = (entry[0], entry[1], tuple([(3, 1 << i) for i in range(7)] + [(0xFF, 0)] * 3 + [(0, 1), (0, 8)]),
				         ((0,) * 12, (0,), (0,), (0, 0, 0, 0), (0,), (0,), False, 1))
			if name in CODE_REMOTES:
				entry = (entry[0], entry[1], tuple((3, 1 << CODE_REMOTES[name][i]) if i in CODE_REMOTES[name] else (0xFF, 0) for i in range(12)),
				         ((0,) * 12, (0,), (0,), (0, 0, 0, 0), (0,), (0,), False, 3))
			if name in WAVE_REMOTES:
				entry = (entry[0], entry[1], tuple([(3, 1 << i) for i in range(8)] + [(0xFF, 0)] * 4),
				         ((0,) * 12, (0,), (0,), (0, 0, 0, 0), (0,), (0,), False, 2))
			if name in MOTION_HANDLES:
				entry = (entry[0], entry[1], entry[2], ((0,) * 12, (0,), (0,), (0, 0, 0, 0), (0,), (0,), False, 5 if name in MOTION_FORWARD else 4))
			if entry not in port_table:
				port_table.append(entry)
			if own:
				board = board_of(machine, configs, maps, base_configs, base_maps)
				# A map the set's own class overrides
				if board["map"] and cls + "::" + board["map"].split("::")[-1] in maps:
					board["map"] = cls + "::" + board["map"].split("::")[-1]
				board["eeprom"] = board["eeprom"] or I2C_REGISTERS.get(cls, 0)
				wiring = eeprom_wiring(board, text + base_text) if board["eeprom"] or board["microwire"] else (2, 0, 1, 0, 0)
				board = board_entry(board, maps, base_maps, adc_axes(board, text + base_text, resolve_ports(blocks, ports) if ports in blocks else {}), cls in BANKS) + wiring + (SET_BANKS.get(name, BANKS.get(cls, NO_BANK)),)
				if name in OWN_RAMS:
					board = board[:2] + OWN_RAMS[name] + board[4:]
				if name in OWN_EEPROMS:
					size, *lines = OWN_EEPROMS[name]
					board = board[:4] + (size,) + board[5:-6] + (*lines, 0, 0) + board[-1:]
			else:
				flags = ("PLUG_BOARD_CUSTOM",)
				family, kind = MOVED.get(name, (family_of(path), machine))
				# Sprites take the first 256 colours whatever the palette control's bank bit says
				reset = re.search(r"\b%s::machine_reset\s*\(\s*\)\s*\{(.*?)\n\}" % cls, text, re.S)
				if reset and "set_legacy_video_mode" in reset.group(1):
					flags += ("PLUG_BOARD_SPRITES_LOW",)
				# SDRAM on chip select 1: the machine configurations MAME gives a ROM and RAM
				ram_words = 0
				if family_of(path) == "PLUG_FAMILY_GPL16250" and (machine.endswith("_romram") or machine == "mobigo"):
					flags += ("PLUG_BOARD_CS1_RAM",)
					ram_words = 0x400000
				# Booted from NAND flash: 64K words of RAM on chip select 0 and SDRAM on chip select 1
				if family == "PLUG_FAMILY_GPL16250" and "_nand" in kind:
					flags += ("PLUG_BOARD_NAND",)
					flags += ("PLUG_BOARD_NAND_2048",) if "_2048" in kind else ()
					flags += ("PLUG_BOARD_NAND_128",) if "_2048_128" in kind else ()
					flags += ("PLUG_BOARD_GPL_B",) if "gpl16258vb" in machine else ()
					ram_words = 0x1000000 if init in ("nand_init_32mb", "nand_kiugames") else 0x400000
				# Booted from SPI flash, with NAND flash beside it for the games
				if machine == "mobigo2":
					flags += ("PLUG_BOARD_SPI", "PLUG_BOARD_NAND", "PLUG_BOARD_NAND_2048")
					ram_words = 0x400000
				# Booted from SPI flash, with the same two RAMs: the flash's boot header gives chip select 1 32 MB on
				# most of these boards and 8 MB on the ones with a cartridge slot
				if family_of(path) == "PLUG_FAMILY_GPL16250" and "_gpspispi" in machine:
					flags += ("PLUG_BOARD_SPI",)
					ram_words = 0x400000 if machine.endswith("_bkrankp") else 0x1000000
				# A handheld whose port D picks the quarter-megaword bank of ROM in a megaword window (MAME's lead)
				# with a 160x128 LCD, which shows the picture's top left
				if cls == "gameu_handheld_game_state":
					flags += ("PLUG_BOARD_PORTD_BANK", "PLUG_BOARD_LCD_160")
				if name in RADIOS:
					flags += ("PLUG_BOARD_PORTA_BANK",)
					# The menu copies a game to RAM whole and sets chip select 1 to 8M words, which the biggest one needs
					ram_words = 0x800000
				if cls == "beijuehh_game_state":   # (MAME's lead)
					flags += ("PLUG_BOARD_PORTBD_BANK",)
				if name in FRAME_END_WAITERS:
					flags += ("PLUG_BOARD_FRAME_END",)
				eeprom, sda, scl = GPL_EEPROMS.get(name, (0, 32, 1))
				board = (0x400000, True, 0, ram_words, eeprom, 0, 0, 0, 0, 0, 0, 256, flags, sda // 16, sda % 16, scl, 0, 0, NO_BANK)
			if board not in board_table:
				board_table.append(board)
			if name not in roms:
				sys.exit("mksets: set %08x has no ROM list" % crc(name))
			steps, disk = steps_of(name, calls(roms[name]))
			if family_of(path) == "PLUG_FAMILY_POLLUX":   # its flash, and its cartridges', as the reader gave them
				for step in steps:
					step[8] = []
					step[6] = 1
			if family_of(path) == "PLUG_FAMILY_BEENA":   # its big-endian code is read as it lies
				for step in steps:
					if step[0] == "PLUG_STEP_REGION":
						step[8] = []
			set_flags = (["PLUG_SET_NOT_WORKING"] if "MACHINE_NOT_WORKING" in flags else []) + (["PLUG_SET_DISK"] if disk else [])
			first = len(all_steps)
			all_steps += steps
			sets.append((crc(name), 0 if parent == "0" else crc(parent), MOVED.get(name, (family_of(path),))[0], crc(OWN_MACHINES.get(name, machine)), crc(ports), crc(init),
				SCRAMBLES.get(init, 0), SERIAL_IDS[name] + 1 if name in SERIAL_IDS else 0,
				PULSE_ORDER.index(PULSES.get(name, PULSES.get(cls))) + 1 if name in PULSES or cls in PULSES else 0,
				1 if name in KEY_CHIPS else 2 if cls in SEQUENCE_CHIPS else 12 if cls in REPLY_CHIPS else 16 if cls in CONTROLLER_CHIPS else 32 if cls in TOUCH_CHIPS else 64 if name in MICE else 128 if name in CHECK_CHIPS else 256 if name in MOTION_CAMERAS else 512 if name in VOICES else CLOCK_CHIPS.get(name, 0) | 4096 * (name in CARDS) | 8192 * (name in ON_THEIR_SIDE) | 16384 * (name in LOCKED) | 32768 * (name in CELLS) | 65536 * (name in ON_THE_OTHER) | 131072 * (name in FRAME_PULSES) | 262144 * (name in LENSES) | 524288 * (name in LENSES_BESIDE) | 8388608 * (ports in SHIFTED_PADS) | 1048576 * (name in SPEECH_CHIPS) | 2097152 * (ports in UART_REMOTES) | 4194304 * (name in STRUMMED) | 16777216 * (name in BIKES) | 33554432 * (name in DESKS),
				set_flags, first, len(steps), port_table.index(entry), board_table.index(board),
				PEN_ORDER.index(PENS[name]) + 1 if name in PENS else 0,
				KEY_ORDER.index(KEYS.get(name) or KEYS[ports]) + 1 if name in KEYS or ports in KEYS else 0,
				PIN_ORDER.index(PINS[name]) + 1 if name in PINS else 0))
			for listed in re.findall(r"SOFTWARE_LIST\s*\([^)]*\)\s*\.\s*set_original\s*\(\s*\"(\w+)\"", configs.get(machine, "")):
				if listed.startswith(CART_LISTS) and listed not in hosts:
					hosts[listed] = (name, sets[-1], board)
			for listed, filt in re.findall(r"SOFTWARE_LIST\s*\([^)]*\)\s*\.\s*set_original\s*\(\s*\"(\w+)\"\s*\)(?:\s*\.\s*set_filter\s*\(\s*\"(\w+)\"\s*\))?", configs.get(machine, "")):
				key = (listed, filt or None)
				if listed in XAVIX_CART_LISTS and (key not in xavix_hosts or (xavix_hosts[key][3] and parent == "0")):
					xavix_hosts[key] = (name, sets[-1], board, parent != "0", steps)

	# Each cartridge: a set whose parent is its host, on the host's board with the cartridge's EEPROM. The
	# cartridge's ROM takes the program ROM's place, so the host's own files aren't needed
	names = {s[0] for s in sets}
	for listed, (host, host_set, host_board) in sorted(hosts.items()):
		for entry in ET.parse(os.path.join(sys.argv[1], "hash", listed + ".xml")).getroot().findall("software"):
			# A cartridge sharing a set's name goes by its list's name and its own, and loads by its files
			name = entry.get("name") if crc(entry.get("name")) not in names else listed + ":" + entry.get("name")
			if crc(name) in names:
				sys.exit("mksets: cartridge %08x has a set's name" % crc(name))
			names.add(crc(name))
			slot = entry.find("part/feature[@name='slot']")
			board = host_board[:4] + (CART_EEPROMS.get(slot.get("value") if slot is not None else "rom", host_board[4]),) + host_board[5:]
			if board not in board_table:
				board_table.append(board)
			steps = cart_steps(entry)
			first = len(all_steps)
			all_steps += steps
			sets.append((crc(name), crc(host)) + host_set[2:10] + (host_set[10] + ["PLUG_SET_CART"], first,
				len(steps), host_set[13], board_table.index(board), *host_set[15:]))

	for listed in sorted({k[0] for k in xavix_hosts}):
		for entry in ET.parse(os.path.join(sys.argv[1], "hash", CART_FILES.get(listed, listed) + ".xml")).getroot().findall("software"):
			feat = entry.find("sharedfeat[@name='compatibility']")
			wants = feat.get("value").split(",") if feat is not None else []
			key = next(((listed, w) for w in wants if (listed, w) in xavix_hosts), (listed, None))
			if key not in xavix_hosts:
				continue
			host, host_set, host_board, _, host_steps = xavix_hosts[key]
			name = entry.get("name") if crc(entry.get("name")) not in names else listed + ":" + entry.get("name")
			if crc(name) in names:
				sys.exit("mksets: cartridge %08x has a set's name" % crc(name))
			names.add(crc(name))
			slot = entry.find("part/feature[@name='slot']")
			board = host_board[:4] + (XAVIX_CART_EEPROMS.get(slot.get("value") if slot is not None else "rom", 0),) + host_board[5:]
			if board not in board_table:
				board_table.append(board)
			steps = [list(step) for step in host_steps] + cart_steps(entry, SWAPPED_LISTS.get(listed, ()))
			first = len(all_steps)
			all_steps += steps
			sets.append((crc(name), crc(host)) + host_set[2:10] + (host_set[10] + ["PLUG_SET_CART"], first,
				len(steps), host_set[13], board_table.index(board), *host_set[15:]))

	# The Beena's barcode cards, and the reader each of the three came with: its bits, how many reads a stripe lasts and
	# whether its stripes stand apart
	readers, cards = [], []
	for listed, name, reader in (("sega_beena_cart", "anpaabc", (12, 5, 1)), ("sega_beena_cart", "denshaca", (12, 32, 1)),
			("tvochken", "tvochken", (16, 32, 0))):
		entry = ET.parse(os.path.join(sys.argv[1], "hash", listed + ".xml")).getroot().find("software[@name='%s']" % name)
		first = len(cards)
		for part in entry.findall("part"):
			code = part.find("feature[@name='barcode']")
			if code is not None:
				rom = part.find("dataarea/rom[@crc]")
				cards.append((int(code.get("value"), 16), int(rom.get("crc"), 16) if rom is not None else 0))
		readers.append((crc(name), first, len(cards) - first) + reader)

	made = "// Made by tools/mksets.py from MAME 0.289's plug-and-play drivers; edit the tool, not this.\n"
	with open(os.path.join(sys.argv[2], "regions.h"), "w") as f:
		f.write(made + "#pragma once\n\n// The regions, by MAME's tags, in the order the drivers first name them.\nenum PlugRegion {\n")
		for t in TAGS:
			f.write("\tPLUG_R_%s,\n" % re.sub(r"[^A-Z0-9]", "_", t.upper()))
		f.write("\tPLUG_REGIONS\n};\n")
	inc = open(os.path.join(sys.argv[2], "sets.inc"), "w")

	def out(line=""):
		inc.write(line + "\n")

	out(made.rstrip())
	out()
	out("const char* const plugRegionNames[PLUG_REGIONS] = {")
	for t in TAGS:
		out('\t"%s",' % t)
	out("};")
	out()
	out("static const struct PlugStep plugSteps[] = {")
	for s in all_steps:
		op, region, fname, file_crc, offset, length, group, skip, f = s[:9]
		size = s[9] if len(s) > 9 else length
		out("\t{%s, %d, 0x%08x, 0x%08x, 0x%08x, 0x%08x, 0x%08x, %d, %d, %s}," % (
			op, region, fname, file_crc, offset, length, size, group, skip, "|".join(f) or "0"))
	out("};")
	out()
	out("const struct PlugPorts plugPorts[] = {")
	for idle, driven, buttons, *matrix in port_table:
		out("\t{{0x%04x, 0x%04x, 0x%04x}, {0x%04x, 0x%04x, 0x%04x}, {%s}, {%s}%s}," % (idle + driven + (
			", ".join("%d" % b[0] for b in buttons), ", ".join("0x%04x" % b[1] for b in buttons),
			"".join(", {%s}" % ", ".join("%d" % v for v in part) for part in (matrix[0][:3] if matrix else ((0,),) * 3)) + ", " + ("true, " if matrix and matrix[0][3][0] else "false, ") + "{%d, %d}, " % (matrix[0][3][1:3] if matrix else (0, 0)) + "%d, " % (matrix[0][3][3] if matrix else 0) + "{%s}" % ", ".join("%d" % v for v in (matrix[0][5] if matrix and len(matrix[0]) > 5 else (0,))) + (", true" if matrix and len(matrix[0]) > 6 and matrix[0][6] else ", false") + ", %d" % (matrix[0][7] if matrix and len(matrix[0]) > 7 else 0) + ", {%s}" % ", ".join("%d" % v for v in (matrix[0][4] if matrix and len(matrix[0]) > 4 else (0,))) + (", true" if matrix and len(matrix[0]) > 8 else ""))))
	out("};")
	out()
	out("const struct PlugBoard plugBoards[] = {")
	for rom, mirrored, ram, ram_words, eeprom, adc, x, y, turned, pedal, most, sprites, flags, port, sda, scl, cs, do, bank in board_table:
		how = {"U": "PLUG_LINE_UPPER", "T": "PLUG_LINE_TURNED", "H": "PLUG_LINE_HIGH", "F": "PLUG_LINE_FLIP",
		       "L": "PLUG_LINE_LATCHED", "R": "PLUG_LINE_RAM", "K": "PLUG_LINE_KEPT"}
		bank_lines = ", ".join("{%d, %d, %d, %s}" % (p, pin, shift, "|".join(how[c] for c in h) or "0")
			for p, pin, shift, h in bank)
		out("\t{0x%06x, %s, 0x%06x, 0x%06x, %d, %d, %d, %d, %d, %d, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x, %d, %d, {%s}, %s}," % (rom,
			"true" if mirrored else "false", ram, ram_words, eeprom, port, sda, scl, cs, do, adc, x, y, turned, pedal, most, sprites,
			len(bank), bank_lines or "{0}", "|".join(flags) or "0"))
	out("};")
	out()
	out("static const struct PlugSet plugSets[] = {")
	for name, parent, family, machine, ports, init, scramble, serial, pulse, key, flags, first, count, index, board, pen, keys, wired in sets:
		out("\t{0x%08x, 0x%08x, %s, 0x%08x, 0x%08x, 0x%08x, %s, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d}," % (
			name, parent, family, machine, ports, init, "|".join(flags) or "0", first, count, index, board, scramble,
			serial, pulse, key, pen, keys, wired))
	out("};")
	out()
	out("const struct PlugPulse plugPulses[] = {")
	out("\t{0},")
	for p in PULSE_ORDER:
		out("\t{%d, %d, %d, {%d, %d}, {%d, %d}}," % (p[0], p[1], p[2], p[3], p[5], p[4], p[6]))
	out("};")
	out()
	out("const struct PlugPins plugPins[] = {")
	out("\t{{0}, {0}, 0, 0, 0},")
	for p in PIN_ORDER:
		across = ", ".join(map(str, p[12:24])) if any(p[12:24]) else "0"
		out("\t{{%s}, {%s}, %s}," % (", ".join(map(str, p[:12])), across, "%d, %d, %d" % p[24:]))
	out("};")
	out()
	out("const struct PlugTyping plugTyping[] = {")
	out("\t{{0}, {0}},")
	for keys in TYPING:
		assert len(keys) == 53
		places = [[(ord(p[0]) - 65) * 16 + int(p[1:]) + 1 for p in k.split("/")] if k != "-" else [0, 0] for k in keys]
		out("\t{{%s}, {%s}}," % tuple(", ".join(str(p[i]) for p in places) for i in (0, 1)))
	out("};")
	out()
	out("const struct PlugPen plugPens[] = {")
	out("\t{0},")
	for p in PEN_ORDER:
		out("\t{%d, %d, %d, %d, %s%s}," % (p[:4] + ("true" if p[4] else "false", ", true" if p[5:] else ", false")))
	out("};")
	out()
	out("const struct PlugReader plugReaders[] = {")
	for r in readers:
		out("\t{0x%08x, %d, %d, %d, %d, %d}," % r)
	out("\t{0, 0, 0, 0, 0, 0},")
	out("};")
	out()
	out("const struct PlugCard plugCards[] = {")
	for c in cards:
		out("\t{0x%04x, 0x%08x}," % c)
	out("};")
	out()
	out("const struct PlugKeys plugKeys[] = {")
	out("\t{{0}, {0}},")
	for keys in KEY_ORDER:
		places = [keys.get(i) for i in range(24)]
		out("\t{{%s}, {%s}}," % (", ".join("%d" % (1 + p[0] * 16 + p[1] if p else 0) for p in places),
			", ".join("%d" % (1 + p[2] * 16 + p[3] if p else 0) for p in places)))
	out("};")
	out()

	inc.close()


main()
