# What the standalone app (Arqulators' app/) is for this core: its names, Android package, look and the
# games it opens. CMake writes them into app-info.h for the C code.
set(APP_ID arq_plug)
set(APP_NAME arqPLUG)
set(APP_WORDMARK ARQPLUG)
set(APP_ACCENT Mustard)
set(APP_JAVA_PACKAGE org.arq_plug.app)
set(APP_JAVA_CLASS Arq_plug)
# Its version, and how it's built: the CMake option that turns it on, and its target.
set(APP_VERSION 0.1)
set(APP_BUILD_OPTION ARQ_PLUG_APP)
set(APP_BUILD_TARGET arq_plug-app)
# For the desktop: what it is, and the files it opens.
set(APP_COMMENT "Plug-and-play TV game emulator")
set(APP_MIME application/zip)
# The television's picture: the window is a multiple of it before a set says its own.
set(APP_WINDOW 320 240)
# The game list's files: each set's archive, opened whole.
set(APP_EXTENSIONS zip 7z)
set(APP_ARCHIVED)
# The systems: each one's key (its folder setting is <key>_folder), name, and the folder names it's
# found by in the Games folder (its key and these, any case).
set(APP_SYSTEMS plugnplay)
set(APP_SYSTEM_plugnplay "Plug and Play" plug "plug and play" tvgames)
# The keyboard's default keys, as SDL names them (NONE for none), in libretro's order: B, Y, Select,
# Start, Up, Down, Left, Right, A, X, L, R, L2, R2, L3, R3. APP_BUTTON_NAMES names them in the menus,
# - for one the core doesn't use, and APP_BUTTON_ORDER lists them by libretro's numbers.
# For now the RetroPad's own names: each board's controller gets its names as it's mapped.
set(APP_KEYS Z A BACKSPACE RETURN UP DOWN LEFT RIGHT X S Q W NONE NONE NONE NONE)
set(APP_BUTTON_NAMES B Y Select Start "D-Pad Up" "D-Pad Down" "D-Pad Left" "D-Pad Right" A X L R - - - -)
# A, B, X, Y, Start, Select, the D-pad, then L and R.
set(APP_BUTTON_ORDER 8 0 9 1 3 2 4 5 6 7 10 11 12 13 14 15)
# Help texts that name the console's buttons and what the app draws over its picture.
set(APP_HELP_SWAP "Off: A is the right button, as on a RetroPad. On: A and B swap, and X and Y.")
