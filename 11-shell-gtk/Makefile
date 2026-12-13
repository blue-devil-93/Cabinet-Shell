# 11 Shell - GTK
#
# Natively: build inside an MSYS2 "MINGW64" shell with the GTK3 development
# packages (pacman -S mingw-w64-x86_64-toolchain mingw-w64-x86_64-gtk3
# mingw-w64-x86_64-gdk-pixbuf2), then `make`.
#
# Cross from Linux: `make CROSS=x86_64-w64-mingw32-` with a mingw-w64 sysroot
# that has GTK3 in it, e.g.
#
#   make CROSS=x86_64-w64-mingw32- \
#        PKG_CONFIG_LIBDIR=$HOME/mingw64/lib/pkgconfig
#
# `make MINGW=1` is the same as CROSS=x86_64-w64-mingw32-.
#
# Shared code lives in lib/ and is built into five static libraries:
#   libwinutil.a   Win32/GLib paths, string conversion, shell open, clipboard
#   libicons.a     shell icon extraction (COM, SHGetFileInfo, window icons)
#   libgtkui.a     GTK boilerplate (theme CSS, menu items, monitor size)
#   libsplash.a    the "System Component Loader" screen
#   libuninstall.a the Programs and Features registry list
#
# Targets: all (default), extras, assets, clean, check-toolchain, help.
SRC_DIR   ?= 0-6-beta
LIB_DIR   ?= lib
BUILD_DIR ?= build

OBJ_DIR := $(BUILD_DIR)/obj
LIB_OUT := $(BUILD_DIR)/lib

# Paint's toolbox pictures, in Paintbrush tool order.
PAINT_DIR     := $(SRC_DIR)/paint
PAINT_ICONS   := scissors pick spray text colour-eraser eraser fill brush \
                 curve line rect rect-filled round round-filled ellipse \
                 ellipse-filled polygon polygon-filled
PAINT_ICONLIB := $(BUILD_DIR)/paintbrush-icons.dll

MINGW ?= 0
ifeq ($(MINGW),1)
CROSS ?= x86_64-w64-mingw32-
endif

CC         := $(CROSS)gcc
CXX        := $(CROSS)g++
AR         := $(CROSS)ar
WINDRES    := $(CROSS)windres
PKG_CONFIG ?= pkg-config
# png2c runs on the build machine, not on Windows, so it uses the host compiler
# even in a cross build.
HOSTCXX  ?= g++

PKGS := gtk+-3.0 gdk-pixbuf-2.0

GTK_CFLAGS := $(shell $(PKG_CONFIG) --cflags $(PKGS) 2>/dev/null)
GTK_LIBS   := $(shell $(PKG_CONFIG) --libs $(PKGS) 2>/dev/null)

# The Archive Manager reads ZIP, RAR, 7z and tar.gz through libarchive (BSD
# licence), the library behind bsdtar.  It is the one dependency outside the
# GTK stack: `mingw-w64-x86_64-libarchive` on MSYS2, `libarchive-dev` when
# cross building.  A static libarchive also needs the compressors it was built
# with, which is what the extra -l flags below are for.
ARCHIVE_CFLAGS := $(shell $(PKG_CONFIG) --cflags libarchive 2>/dev/null)
ARCHIVE_LIBS   := $(shell $(PKG_CONFIG) --static --libs libarchive 2>/dev/null) \
                  -lz -llzma -lbz2 -lzstd -lbcrypt

WARN_C   := -Wall -Wno-unused-parameter -Wno-sign-compare
WARN_CXX := -Wall -Wno-unused-parameter -Wno-sign-compare \
            -Wno-missing-field-initializers -Wno-reorder

# The shell prototype uses Windows 8+ shell APIs (SHCreateItemFromParsingName,
# PathCchRemoveFileSpec), which mingw-w64 hides unless the SDK level says so.
# STRSAFE_NO_DEPRECATE: mingw's strsafe.h otherwise turns wcscpy() into a
# poisoned identifier when the shell headers are pulled in.
DEFINES := -D_WIN32_WINNT=0x0603 -DNTDDI_VERSION=0x06030000 \
           -DSTRSAFE_NO_DEPRECATE

INCLUDES := -I$(LIB_DIR)/winutil -I$(LIB_DIR)/icons -I$(LIB_DIR)/gtkui \
            -I$(LIB_DIR)/splash -I$(LIB_DIR)/uninstall \
            -I$(SRC_DIR)/cab-res

CXXFLAGS ?= -O2 -std=c++17
CFLAGS   ?= -O2
CXXFLAGS += $(WARN_CXX) $(DEFINES) $(INCLUDES) $(GTK_CFLAGS)
CFLAGS   += $(WARN_C) $(DEFINES) $(INCLUDES) $(GTK_CFLAGS)

WIN_GUI ?= -mwindows

# Shared libraries, in link order (dependants before their dependants).
# comdlg32 and ole32: the native open/save/folder dialogs in libwinutil
# (GetOpenFileNameW, GetSaveFileNameW, SHBrowseForFolderW) live there, so
# every program that links the library needs them.
SHARED_LIBS := -L$(LIB_OUT) -lsplash -luninstall -lgtkui -licons -lwinutil \
               -lcomdlg32 -lole32

.DEFAULT_GOAL := all
.PHONY: all extras assets clean check-toolchain help

# Every program built by a plain `make`.
PROGRAMS := \
        $(BUILD_DIR)/cabinet.exe \
        $(BUILD_DIR)/desk_viewer.exe \
        $(BUILD_DIR)/splash.exe \
        $(BUILD_DIR)/shellbar.exe \
        $(BUILD_DIR)/imageviewer.exe \
        $(BUILD_DIR)/openwith.exe \
        $(BUILD_DIR)/control-panel.exe \
        $(BUILD_DIR)/monitor-settings.exe \
        $(BUILD_DIR)/uninstall.exe \
        $(BUILD_DIR)/calculator.exe \
        $(BUILD_DIR)/textpad.exe \
        $(BUILD_DIR)/paint.exe \
        $(BUILD_DIR)/charmap.exe \
        $(BUILD_DIR)/soundcontrol.exe \
        $(BUILD_DIR)/archiver.exe \
        $(BUILD_DIR)/mines.exe \
        $(BUILD_DIR)/lint.exe \
        $(BUILD_DIR)/trayhost.exe \
        $(BUILD_DIR)/traybox.exe \
        $(BUILD_DIR)/theme.exe \
        $(BUILD_DIR)/register_taskbar.exe \
        $(BUILD_DIR)/taskman.exe \
        $(BUILD_DIR)/run.exe \
        $(BUILD_DIR)/find.exe \
        $(BUILD_DIR)/killshell.exe

all: $(PROGRAMS) $(PAINT_ICONLIB) assets | check-toolchain

help:
	@echo "targets: all (default), extras, assets, clean, check-toolchain"
	@echo "vars:    SRC_DIR BUILD_DIR CROSS MINGW PKG_CONFIG WIN_GUI CFLAGS CXXFLAGS"
	@echo "example: make MINGW=1"
	@echo ""
	        	@echo "all       the main programs in $(BUILD_DIR)/, plus assets"
	@echo "extras    splash-fixed.exe, uninstall-gshell.exe"

# Fail early with an actionable message instead of a wall of missing headers.
check-toolchain:
	@command -v $(CXX) >/dev/null 2>&1 || { \
		echo "error: $(CXX) not found."; \
		echo "  MSYS2: pacman -S mingw-w64-x86_64-toolchain"; \
		echo "  Linux: apt install g++-mingw-w64-x86-64"; \
		exit 1; }
	@$(PKG_CONFIG) --exists $(PKGS) || { \
		echo "error: GTK3 development files not found for $(CXX)."; \
		echo "  MSYS2: pacman -S mingw-w64-x86_64-gtk3 mingw-w64-x86_64-gdk-pixbuf2"; \
		echo "  cross: PKG_CONFIG_LIBDIR=<sysroot>/lib/pkgconfig"; \
		exit 1; }

$(BUILD_DIR) $(OBJ_DIR) $(LIB_OUT):
	mkdir -p "$@"

## --- shared libraries -------------------------------------------------

$(OBJ_DIR)/winutil.o: $(LIB_DIR)/winutil/winutil.c | $(OBJ_DIR) check-toolchain
	$(CC) $(CFLAGS) -c -o "$@" "$<"

$(OBJ_DIR)/icons.o: $(LIB_DIR)/icons/icons.cpp | $(OBJ_DIR) check-toolchain
	$(CXX) $(CXXFLAGS) -c -o "$@" "$<"

$(OBJ_DIR)/gtkui.o: $(LIB_DIR)/gtkui/gtkui.cpp | $(OBJ_DIR) check-toolchain
	$(CXX) $(CXXFLAGS) -c -o "$@" "$<"

$(OBJ_DIR)/splash.o: $(LIB_DIR)/splash/splash.cpp | $(OBJ_DIR) check-toolchain
	$(CXX) $(CXXFLAGS) -c -o "$@" "$<"

$(OBJ_DIR)/uninstall_list.o: $(LIB_DIR)/uninstall/uninstall_list.c | $(OBJ_DIR) check-toolchain
	$(CC) $(CFLAGS) -c -o "$@" "$<"

$(LIB_OUT)/libwinutil.a: $(OBJ_DIR)/winutil.o | $(LIB_OUT)
	$(AR) rcs "$@" "$^"

$(LIB_OUT)/libicons.a: $(OBJ_DIR)/icons.o | $(LIB_OUT)
	$(AR) rcs "$@" "$^"

$(LIB_OUT)/libgtkui.a: $(OBJ_DIR)/gtkui.o | $(LIB_OUT)
	$(AR) rcs "$@" "$^"

$(LIB_OUT)/libsplash.a: $(OBJ_DIR)/splash.o | $(LIB_OUT)
	$(AR) rcs "$@" "$^"

$(LIB_OUT)/libuninstall.a: $(OBJ_DIR)/uninstall_list.o | $(LIB_OUT)
	$(AR) rcs "$@" "$^"

SHARED_LIB_FILES := $(LIB_OUT)/libwinutil.a $(LIB_OUT)/libicons.a $(LIB_OUT)/libgtkui.a \
                    $(LIB_OUT)/libsplash.a $(LIB_OUT)/libuninstall.a
SHARED_HEADERS := $(wildcard $(LIB_DIR)/*/*.h)

## --- resource DLL -----------------------------------------------------

# Embed the cab-res PNGs and produce the DLL plus its import library.
$(BUILD_DIR)/cab-res-resources.o: \
	$(SRC_DIR)/cab-res/resources.rc \
	$(SRC_DIR)/cab-res/resources.h \
	$(wildcard $(SRC_DIR)/cab-res/*.png) | $(BUILD_DIR)
	cd "$(SRC_DIR)/cab-res" && \
		$(WINDRES) resources.rc -O coff -o "$(abspath $@)"

$(BUILD_DIR)/cab-res.dll $(BUILD_DIR)/libcab-res.a &: \
	$(BUILD_DIR)/cab-res-resources.o \
	$(SRC_DIR)/cab-res/pngdll.c \
	$(SRC_DIR)/cab-res/pngdll.h | check-toolchain
	$(CC) -shared -o "$(BUILD_DIR)/cab-res.dll" \
		"$(SRC_DIR)/cab-res/pngdll.c" "$(BUILD_DIR)/cab-res-resources.o" \
		-Wl,--out-implib,"$(abspath $(BUILD_DIR)/libcab-res.a)" \
		$(GTK_CFLAGS) $(GTK_LIBS) -lgdi32 -lole32

## --- programs ---------------------------------------------------------

# Main Cabinet file manager; keeps the existing PtkFileTask transfer code.
$(BUILD_DIR)/cabinet.exe: \
	$(SRC_DIR)/cabinet.cpp $(SRC_DIR)/file-task-win.cpp \
	$(SRC_DIR)/file-task-win.h $(BUILD_DIR)/libcab-res.a \
	$(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) \
		-o "$@" "$(SRC_DIR)/cabinet.cpp" "$(SRC_DIR)/file-task-win.cpp" \
		-L"$(BUILD_DIR)" -lcab-res $(SHARED_LIBS) $(GTK_LIBS) \
		-lshlwapi -lole32 -luuid -lcomctl32 -lshell32 -luxtheme

$(BUILD_DIR)/desk_viewer.exe: $(SRC_DIR)/desktop.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lole32 -luuid -lcomdlg32 -lshlwapi

$(BUILD_DIR)/splash.exe: $(SRC_DIR)/splash.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lpathcch -lshlwapi

$(BUILD_DIR)/shellbar.exe: $(SRC_DIR)/shellbar.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) \
		-lgdi32 -luser32 -lshell32 -lole32 -luuid -lshlwapi

$(BUILD_DIR)/imageviewer.exe: $(SRC_DIR)/imageviewer.c $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CC) $(CFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lole32 -luuid -lshell32 -lcomdlg32 -lgdi32 -luser32

$(BUILD_DIR)/openwith.exe: $(SRC_DIR)/openwith-gtk3-handler.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lshlwapi -lole32 -luuid -lcomctl32 \
		-lshell32 -luxtheme -lversion

$(BUILD_DIR)/control-panel.exe: $(SRC_DIR)/control.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lgdi32 -luser32 -lshell32 -lole32 -luuid

$(BUILD_DIR)/monitor-settings.exe: $(SRC_DIR)/monitor_settings.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -luser32

# A port of MATE Calculator: basic and advanced modes, history, memory.
$(BUILD_DIR)/calculator.exe: $(SRC_DIR)/calculator.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS)

$(BUILD_DIR)/uninstall.exe: $(SRC_DIR)/uninstall.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -ladvapi32 -lshlwapi -lshell32

# Character Map: pick a font and a Unicode block, copy characters.
$(BUILD_DIR)/charmap.exe: $(SRC_DIR)/charmap.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS)

# Volume Control: the default output device through Core Audio, the way 3RVX
# drives the system volume.
$(BUILD_DIR)/soundcontrol.exe: $(SRC_DIR)/soundcontrol.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lole32 -luuid -lmmdevapi

# Archive Manager: Engrampa/File Roller for ZIP, RAR, 7z and tar.gz.  It
# shares Cabinet's folder/file bitmaps (cab-res.dll) for its list view.
$(BUILD_DIR)/archiver.exe: $(SRC_DIR)/archiver.cpp $(BUILD_DIR)/libcab-res.a \
	$(SHARED_LIB_FILES) $(SHARED_HEADERS)
	@if [ -z "$(ARCHIVE_LIBS)" ] || ! echo '$(ARCHIVE_LIBS)' | grep -q -- '-larchive'; then \
		echo "archiver.exe needs libarchive: install libarchive (pkg-config libarchive)"; \
		exit 1; \
	fi
	$(CXX) $(CXXFLAGS) $(ARCHIVE_CFLAGS) $(WIN_GUI) -o "$@" "$<" \
		-L"$(BUILD_DIR)" -lcab-res $(SHARED_LIBS) $(GTK_LIBS) $(ARCHIVE_LIBS) \
		-lole32 -luuid -lshlwapi -lshell32

# Minesweeper: the GNOME Mines boards and rules, painted with Cairo in the
# sunken/raised style of the Win95 original.
$(BUILD_DIR)/mines.exe: $(SRC_DIR)/mines.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS)

# Lint: FSlint's duplicate and clutter search in Cabinet's list view.  Shares
# the folder/file bitmaps with Cabinet and the Archive Manager.
$(BUILD_DIR)/lint.exe: $(SRC_DIR)/lint.cpp $(BUILD_DIR)/libcab-res.a \
	$(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		-L"$(BUILD_DIR)" -lcab-res $(SHARED_LIBS) $(GTK_LIBS) \
		-lole32 -luuid -lshell32

# Notification area: trayhost.exe answers Shell_NotifyIcon and publishes a
# snapshot; traybox.exe displays it and starts trayhost.exe on launch.
$(BUILD_DIR)/trayhost.exe: $(SRC_DIR)/trayhost.cpp $(SRC_DIR)/trayipc.h | $(BUILD_DIR) check-toolchain
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		-luser32 -lgdi32 -lshell32

# Tiny editor (Leafpad/Mousepad feature set) with native Open/Save dialogs.
$(BUILD_DIR)/textpad.exe: $(SRC_DIR)/textpad.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lcomdlg32

# Paint Rush 1.8: a Paintbrush clone.  Its eighteen toolbox pictures are the
# PNGs in $(SRC_DIR)/paint/icons, staged as build/icons beside the .exe; the
# window and controls are styled by themes/current like every other program.
$(BUILD_DIR)/paint.exe: $(SRC_DIR)/paint/paint.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS) $(PAINT_ICONLIB)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lgmodule-2.0

# The toolbox pictures are packed into paintbrush-icons.dll, which paint.exe
# loads at run time; png2c reads icons/<name>.png and writes the C arrays.
$(OBJ_DIR)/png2c: $(PAINT_DIR)/tools/png2c.cpp | $(OBJ_DIR)
	$(HOSTCXX) -O2 -std=c++17 -o "$@" "$<"

$(OBJ_DIR)/icon_data.inc: $(OBJ_DIR)/png2c \
		$(addprefix $(PAINT_DIR)/icons/,$(addsuffix .png,$(PAINT_ICONS)))
	cd "$(PAINT_DIR)" && "$(abspath $(OBJ_DIR))/png2c" \
		"$(abspath $(OBJ_DIR))/icon_data.inc" $(PAINT_ICONS)

$(OBJ_DIR)/paint_iconpack.o: $(PAINT_DIR)/iconpack.cpp $(PAINT_DIR)/iconpack.h $(OBJ_DIR)/icon_data.inc | $(OBJ_DIR)
	$(CXX) $(CXXFLAGS) -I$(OBJ_DIR) -c -o "$@" "$<"

$(PAINT_ICONLIB): $(OBJ_DIR)/paint_iconpack.o
	$(CXX) -shared -static-libgcc -static-libstdc++ -o "$@" "$^"

$(BUILD_DIR)/traybox.exe: $(SRC_DIR)/traybox.cpp $(SRC_DIR)/trayipc.h $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lshell32 -luser32 -lgdi32

# Theme Switcher: copies C:\Cabshell\themes\<name> to themes\current, which
# is the folder every program loads its gtk.css (and assets/) from.
$(BUILD_DIR)/theme.exe: $(SRC_DIR)/theme.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lshell32

$(BUILD_DIR)/register_taskbar.exe: $(SRC_DIR)/register_panel.c | $(BUILD_DIR) check-toolchain
	$(CC) $(CFLAGS) $(WIN_GUI) -o "$@" "$<" -luser32 -lgdi32

# Task Manager: the lxtask-style process list with End Task.  GetProcessMemoryInfo
# lives in psapi, which is why this program alone links it.
$(BUILD_DIR)/taskman.exe: $(SRC_DIR)/taskman.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lpsapi

# Run: the Windows 95 Run box as a program of its own.
$(BUILD_DIR)/run.exe: $(SRC_DIR)/run.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lshell32 -lole32 -luuid

# Find: the fast file and folder search, built like Lint.
$(BUILD_DIR)/find.exe: $(SRC_DIR)/find.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lole32 -luuid -lshell32

# Close Cabinet Shell: plain Win32, so it still runs when GTK or a theme is
# broken.  It names every shell program and stops the ones that are running.
$(BUILD_DIR)/killshell.exe: $(SRC_DIR)/killshell.c | $(BUILD_DIR) check-toolchain
	$(CC) $(CFLAGS) $(WIN_GUI) -o "$@" "$<" -luser32

# Experimental / alternate builds that are not shipped as the default set.
extras: $(BUILD_DIR)/splash-fixed.exe $(BUILD_DIR)/uninstall-gshell.exe | check-toolchain

$(BUILD_DIR)/splash-fixed.exe: $(SRC_DIR)/splash-fixed.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -lpathcch -lshlwapi

$(BUILD_DIR)/uninstall-gshell.exe: $(SRC_DIR)/uninstall-gshell.cpp $(SHARED_LIB_FILES) $(SHARED_HEADERS)
	$(CXX) $(CXXFLAGS) $(WIN_GUI) -o "$@" "$<" \
		$(SHARED_LIBS) $(GTK_LIBS) -ladvapi32 -lshlwapi

# Copy application-side PNG/CSS assets next to the executables, plus the
# bundled theme folders (used to seed C:\Cabshell\themes on first run).
assets: | $(BUILD_DIR)
	@for f in $(wildcard $(SRC_DIR)/*.png) $(wildcard $(SRC_DIR)/*.css); do \
		cp -u "$$f" "$(BUILD_DIR)/"; \
	done
	@if [ -d "$(SRC_DIR)/themes" ]; then \
		rm -rf "$(BUILD_DIR)/themes"; \
		cp -R "$(SRC_DIR)/themes" "$(BUILD_DIR)/themes"; \
	fi


clean:
	rm -rf "$(BUILD_DIR)"
