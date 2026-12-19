// Made by tools/mksets.py from MAME 0.289's plug-and-play drivers; edit the tool, not this.
#pragma once

// The regions, by MAME's tags, in the order the drivers first name them.
enum PlugRegion {
	PLUG_R_NAND,
	PLUG_R_MAINCPU,
	PLUG_R_BIOS,
	PLUG_R_SPI,
	PLUG_R_NANDROM,
	PLUG_R_I2CMEM,
	PLUG_R_MAINCPU_INTERNAL,
	PLUG_R_BOOT,
	PLUG_R_SPI2,
	PLUG_R_TILES,
	PLUG_R_NORFLASH,
	PLUG_R_NVRAM,
	PLUG_R_SPG290,
	PLUG_R_SEEPROM,
	PLUG_R_EXTROM,
	PLUG_R_EEPROM,
	PLUG_R_FLASH,
	PLUG_R_SERIAL,
	PLUG_R_PROMS,
	PLUG_R_TEMP,
	PLUG_R_EXTRA,
	PLUG_R_REEL_IO,
	PLUG_R_BASE_IO,
	PLUG_R_BIOSX,
	PLUG_R_DATA,
	PLUG_R_MAINROM,
	PLUG_R_INTERNAL,
	PLUG_R_CART,
	PLUG_REGIONS
};
