cmake_minimum_required(VERSION 3.13)
# C only: nothing in arqPLUG's build is C++ (Arqulators' app then draws with SDL's renderer).
project(arqPLUG C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_compile_options(-Wall -Wextra -Wno-unused-parameter)

set(CORE_SOURCES
	src/plug.c
	src/sets.c
	src/scramble.c
	src/i2cmem.c
	src/i2cmem64.c
	src/mwmem.c
	src/spg2xx/spg2xx.c
	src/spg2xx/sound.c
	src/spg2xx/speech.c
	src/gpl/gpl.c
	src/gpl/video.c
	src/team.c
	src/unsp/jit.c
	src/spg2xx/spg110.c
	src/xavix/xavix.c
	src/xavix/video.c
	src/vt1682/vt1682.c
	src/vt1682/video.c
	src/elan/elan.c
	src/elan/video.c
	src/xavix2/xavix2.c
	src/spg29x/score.c
	src/spg29x/spg29x.c
	src/spg29x/sound.c
	src/z80tv/z80tv.c
	src/trkfldch/trkfldch.c
	src/monkey/monkey.c
	src/titan/titan.c
	src/beena/beena.c
	src/beena/video.c
	src/beena/midi.c
	src/beena/synth.c
	src/beena/book.c
	src/w90/w90.c
	src/w90/video.c
	src/pollux/pollux.c
	src/pollux/grp3d.c
	src/gparm/gparm.c
	src/gparm/camera.c
	src/gparm/nandecc.c
	src/gparm/jpeg.c
	src/gparm/keypins.c src/gparm/touch.c
	src/gparm/mouse.c
	src/gparm/panel.c
	src/gparm/sdcard.c
	src/gparm/sensor.c
	src/gparm/video.c
	src/gparm/sound.c
)

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm" AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
	include(CheckCSourceCompiles)
	check_c_source_compiles("#if !defined(__ARM_ARCH) || __ARM_ARCH < 7 || __ARM_ARCH_PROFILE == 'M'
#error not ARMv7-A or later
#endif
int main(void) { return 0; }" ARQ_PLUG_THUMB2)
	# Thumb-2's smaller machine code improves i-cache locality and cuts the binary's size
	if(ARQ_PLUG_THUMB2)
		add_compile_options(-mthumb)
		add_link_options(-mthumb)
	endif()
endif()

# Arqulators, from the arqulators submodule (git submodule update --init): libretro.h and the libretro
# core's options, RetroArch's archive reading (sets in a .zip or .7z), and the app.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/arqulators/CMakeLists.txt)
	message(FATAL_ERROR "arqPLUG builds with the arqulators submodule: git submodule update --init")
endif()
add_subdirectory(arqulators)

# The Pollux's and the Cortex-M4's recompilers, where there is a backend for the host
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
	list(APPEND CORE_SOURCES src/pollux/a64/backend.c src/gparm/a9/a64.c src/gparm/cmjit.c src/gparm/a64/cmbackend.c)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm" AND CMAKE_SIZEOF_VOID_P EQUAL 4)
	list(APPEND CORE_SOURCES src/pollux/a32/backend.c src/gparm/a9/a32.c src/gparm/cmnojit.c)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64" AND NOT WIN32)
	list(APPEND CORE_SOURCES src/pollux/x64/backend.c src/gparm/a9/x64.c src/gparm/cmjit.c src/gparm/x64/cmbackend.c)
else()
	list(APPEND CORE_SOURCES src/gparm/cmnojit.c)
endif()

list(APPEND CORE_SOURCES src/pollux/jit.c src/pollux/ops/backend.c src/gparm/a9/jit.c src/gparm/a9/ops.c)
if(CORE_SOURCES MATCHES "src/pollux/(a64|a32|x64)/")
	set_source_files_properties(src/pollux/jit.c src/gparm/a9/jit.c PROPERTIES COMPILE_DEFINITIONS PLX_NATIVE)
endif()

add_library(arq_plug STATIC ${CORE_SOURCES})
# (a multiplication and a sum made one round otherwise, and only some hosts do that: pictures and sound are to be the same on all)
set_source_files_properties(src/pollux/grp3d.c src/beena/midi.c src/beena/synth.c PROPERTIES COMPILE_OPTIONS -ffp-contract=off)
target_include_directories(arq_plug PUBLIC src)
find_package(Threads REQUIRED)
target_link_libraries(arq_plug PUBLIC m Threads::Threads PRIVATE arqulators-archive arqulators-z80 arqulators-arm arqulators-emit ZLIB::ZLIB)
target_compile_options(arq_plug PRIVATE -O3 -falign-functions=64)
include(CheckIPOSupported)
check_ipo_supported(RESULT ipo)
if(ipo)
	set_property(TARGET arq_plug PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

# Headless runner for sets
add_executable(plugrun tests/plugrun.c)
target_link_libraries(plugrun arq_plug ZLIB::ZLIB m)

# The libretro core, with Arqulators' libretro pieces (core options)
add_library(arq_plug_libretro SHARED libretro/libretro.c libretro/typing.c)
if(ANDROID)
	set_target_properties(arq_plug_libretro PROPERTIES OUTPUT_NAME arq_plug_libretro_android)
endif()
target_link_libraries(arq_plug_libretro arq_plug arqulators-libretro ZLIB::ZLIB m)
set_target_properties(arq_plug_libretro PROPERTIES PREFIX "")
if(APPLE)
	# Apple's linker has no version script; it exports by name and refuses undefined names by itself
	target_link_options(arq_plug_libretro PRIVATE -Wl,-exported_symbol,_retro_*)
else()
	target_link_options(arq_plug_libretro PRIVATE -Wl,--version-script=${ARQULATORS_LINK_SCRIPT} -Wl,--no-undefined)
endif()

# arq_plug, the standalone app: Arqulators' (arqulators/app) with the core linked in, named by app.cmake
option(ARQ_PLUG_APP "Build arq_plug, the standalone SDL2 app" OFF)
if(ARQ_PLUG_APP)
	arqulators_app(arq_plug-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES libretro/libretro.c libretro/typing.c app/hooks.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/libretro
		LIBS arq_plug arqulators-libretro)
endif()

# Drives the libretro core like a frontend and checks save states replay exactly
add_executable(coretest tests/coretest.c)
target_include_directories(coretest PRIVATE arqulators/libretro)
target_link_libraries(coretest ZLIB::ZLIB dl)

# The µ'nSP against its manual, once for each instruction set
foreach(isa 10 11 12 20)
	add_executable(unsptest${isa} tests/unsptest.c)
	target_include_directories(unsptest${isa} PRIVATE src)
	target_compile_definitions(unsptest${isa} PRIVATE UNSP_ISA=${isa})
endforeach()

# Its recompiler against its interpreter
add_executable(unspjittest tests/unspjittest.c src/unsp/jit.c)
target_include_directories(unspjittest PRIVATE src)

# The Pollux's recompiler against its interpreter, where there is one
foreach(source ${CORE_SOURCES})
	if(source MATCHES "^src/pollux/.*(jit|backend)\\.c$")
		list(APPEND PLXTEST_SOURCES ${source})
	endif()
endforeach()
add_executable(plxtest tests/plxtest.c src/pollux/grp3d.c ${PLXTEST_SOURCES})
target_include_directories(plxtest PRIVATE src)
target_link_libraries(plxtest arqulators-arm arqulators-emit m)

# The I2C EEPROM driven like a game drives it
add_executable(scoretest tests/scoretest.c src/spg29x/score.c)
target_include_directories(scoretest PRIVATE src)
add_executable(i2ctest tests/i2ctest.c src/i2cmem.c)
target_include_directories(i2ctest PRIVATE src)
add_executable(i2c64test tests/i2c64test.c src/i2cmem64.c)
target_include_directories(i2c64test PRIVATE src)

# The NAND pages' error correction, against a page of a dump
add_executable(nandecctest tests/nandecctest.c src/gparm/nandecc.c)
target_include_directories(nandecctest PRIVATE src)

# The GeneralPlus ARM chip's JPEG decoder and scaler
add_executable(jpegtest tests/jpegtest.c src/gparm/jpeg.c)
target_include_directories(jpegtest PRIVATE src)
target_link_libraries(jpegtest m)

# The 93C66 EEPROM driven like a game drives it
add_executable(mwtest tests/mwtest.c src/mwmem.c)
target_include_directories(mwtest PRIVATE src)
