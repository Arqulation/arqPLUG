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

It stops on any ROM macro, region flag or entry line it doesn't know, so a new one is seen at once.
"""

import glob
import os
import re
import sys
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
	("xavix2.cpp", "PLUG_FAMILY_XAVIX2"),
	("xavix", "PLUG_FAMILY_XAVIX"),
	("elan", "PLUG_FAMILY_ELAN"),
	("vt1682.cpp", "PLUG_FAMILY_VT1682"),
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
	"""A driver's entry lines: (set, parent, machine configuration, input ports, init, flags)."""
	out = []
	for m in ENTRY.finditer(text):
		a = split_args(m.group(2))
		# year, name, parent, compat, machine, input, class, init, company, title, flags
		if len(a) != 11:
			sys.exit("mksets: an entry line in %s wasn't understood" % name)
		out.append((a[1], a[2], a[4], a[5], a[7], a[10]))
	if len(out) != len(re.findall(r"^\s*(?:CONS|COMP|SYST)\s*\(", text, re.M)):
		sys.exit("mksets: an entry line in %s wasn't understood" % name)
	return out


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
	files = sorted(glob.glob(os.path.join(root, "tvgames/*.cpp"))) + [os.path.join(root, "nintendo/vt1682.cpp")]
	all_steps, sets = [], []
	for path in files:
		text = strip_comments(open(path, encoding="utf-8", errors="replace").read())
		roms = {m.group(1): m.group(2) for m in re.finditer(r"ROM_START\(\s*(\w+)\s*\)(.*?)ROM_END", text, re.S)}
		for name, parent, machine, ports, init, flags in entries(text, os.path.basename(path)):
			if name not in roms:
				sys.exit("mksets: set %08x has no ROM list" % crc(name))
			steps, disk = steps_of(name, calls(roms[name]))
			set_flags = (["PLUG_SET_NOT_WORKING"] if "MACHINE_NOT_WORKING" in flags else []) + (["PLUG_SET_DISK"] if disk else [])
			first = len(all_steps)
			all_steps += steps
			sets.append((crc(name), 0 if parent == "0" else crc(parent), family_of(path), crc(machine), crc(ports), crc(init),
				set_flags, first, len(steps)))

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
	out("static const struct PlugSet plugSets[] = {")
	for name, parent, family, machine, ports, init, flags, first, count in sets:
		out("\t{0x%08x, 0x%08x, %s, 0x%08x, 0x%08x, 0x%08x, %s, %d, %d}," % (
			name, parent, family, machine, ports, init, "|".join(flags) or "0", first, count))
	out("};")
	inc.close()


main()
