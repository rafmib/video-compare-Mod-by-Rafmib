CXXFLAGS = -Ofast -std=c++14 -D__STDC_CONSTANT_MACROS \
		   -Wall -Wextra -Wno-deprecated -Wno-deprecated-declarations \
		   -Wdisabled-optimization -Wctor-dtor-privacy \
		   -Woverloaded-virtual -Wno-unused -Wno-missing-field-initializers
CXXFLAGS += -Isrc -Ithird_party

# Mod by Rafmib: release builds default to no debug info (DEBUG=1 restores -g3);
# EXTRA_CXXFLAGS / EXTRA_LDFLAGS let perf and test builds add flags without editing this file.
DEBUG ?= 0
EXTRA_CXXFLAGS ?=
EXTRA_LDFLAGS ?=

ifeq ($(DEBUG),1)
  CXXFLAGS += -g3
else
  CXXFLAGS += -g0
endif

EXE =

ifneq ($(filter MINGW% Windows_NT,$(shell uname)),)
  EXE = .exe
  ifeq ($(MSYSTEM),UCRT64)
    # MSYS2 UCRT64 toolchain packages (CI integration). Headers/libs are on the
    # default g++ search path; do not pull the Gyan/MinGW download layout.
    CXX = g++
    LDLIBS = -pthread
  else
    include windows_deps.mk
    FFMPEG_VERSION ?= $(GYAN_FFMPEG_VERSION)-$(GYAN_FFMPEG_VARIANT)
    # Fall back to the newest FFmpeg tree already extracted locally when the pinned one is absent
    # (override with make FFMPEG_VERSION=9.0.1-full_build-shared).
    ifeq "$(wildcard ffmpeg-$(FFMPEG_VERSION))" ""
      FFMPEG_VERSION := $(patsubst ffmpeg-%,%,$(lastword $(sort $(wildcard ffmpeg-*-full_build-shared))))
    endif

    FFMPEG_PATH = ffmpeg-$(FFMPEG_VERSION)
    SDL2_PATH = SDL2-devel-$(SDL2_VERSION)-mingw/SDL2-$(SDL2_VERSION)/x86_64-w64-mingw32
    SDL2_TTF_PATH = SDL2_ttf-devel-$(SDL2_TTF_VERSION)-mingw/SDL2_ttf-$(SDL2_TTF_VERSION)/x86_64-w64-mingw32

    CXX = x86_64-w64-mingw32-g++
    CXXFLAGS += -I$(FFMPEG_PATH)/include/ \
                -I$(SDL2_PATH)/include/ \
                -I$(SDL2_PATH)/include/SDL2/ \
                -I$(SDL2_TTF_PATH)/include/
    LDLIBS += -L$(FFMPEG_PATH)/lib/ \
              -L$(SDL2_PATH)/lib/ \
              -L$(SDL2_TTF_PATH)/lib/
  endif
else
  CXX = g++
  LDLIBS = -pthread
endif

# Windows resources (application icons) are compiled with windres and linked into the main executable only, not into the tests.
res_obj =
ifneq ($(filter MINGW% Windows_NT,$(shell uname)),)
  WINDRES ?= windres
  res_obj = src/video_compare_res.o
  # SHGetKnownFolderPath (settings_store.cpp, font_selection.cpp): shell32, ole32 (CoTaskMemFree) and uuid (FOLDERID_*);
  # GetOpenFileNameW (the font picker in font_selection.cpp): comdlg32.
  # WinHTTP (http_get.cpp): the update check.
  LDLIBS += -lshell32 -lole32 -luuid -lcomdlg32 -lwinhttp
endif

CXXFLAGS += $(EXTRA_CXXFLAGS)

ifneq "$(wildcard /opt/homebrew)" ""
  CXXFLAGS += -I/opt/homebrew/include/
  LDLIBS += -L/opt/homebrew/lib/
  BINDIR = /opt/homebrew/bin/
else ifneq "$(wildcard /opt/local)" ""
  CXXFLAGS += -I/opt/local/include/
  LDLIBS += -L/opt/local/lib/
  BINDIR = /opt/local/bin/
else
  CXXFLAGS += -I/usr/local/include/
  LDLIBS += -L/usr/local/lib/
  BINDIR = /usr/local/bin/
endif

ifneq "$(wildcard /usr/include/ffmpeg)" ""
  CXXFLAGS += -I/usr/include/ffmpeg
endif

# Default: don't use pkg-config unless user explicitly enables it
# Usage: make USE_PKG_CONFIG=1
USE_PKG_CONFIG ?= 0

ifeq ($(USE_PKG_CONFIG),1)
  LDLIBS += $(shell pkg-config --libs libavformat libavcodec libavfilter libavutil libswscale libswresample sdl2 SDL2_ttf)
else
  LDLIBS += -lavformat -lavcodec -lavfilter -lavutil -lswscale -lswresample -lSDL2_ttf -lSDL2
endif

# The shell launcher is a separate GUI program (it has its own wWinMain) with its own sources: the gathering and left reference code
# (explorer_gather.cpp) is linked into it and into its unit test, never into video-compare.exe, which keeps the registry code only.
launcher_src = src/shell_launcher.cpp src/explorer_gather.cpp
launcher_obj = $(launcher_src:.cpp=.o)
src = $(filter-out $(launcher_src),$(wildcard src/*.cpp))
obj = $(src:.cpp=.o)
dep = $(obj:.o=.d)
target = video-compare$(EXE)

# video-compare-shell.exe (Windows only): started by the Explorer context menu, it runs video-compare.exe without a console window.
launcher_target =
ifneq ($(filter MINGW% Windows_NT,$(shell uname)),)
  launcher_target = video-compare-shell$(EXE)
endif

# Nothing of the gathering (mutex, spool files, left reference) may be linked into video-compare.exe.
ifneq ($(filter %/explorer_gather.o %/shell_launcher.o,$(obj)),)
$(error explorer_gather.cpp and shell_launcher.cpp belong to video-compare-shell.exe only)
endif

# video-compare-update.exe (Windows only): the APPLY step of the built-in updater (download, SHA-256 check, unzip with miniz, replace the files,
# restart). It has its own sources in src/updater/ (not in src/*.cpp), so none of its code reaches video-compare.exe, and video-compare.exe
# keeps only the update CHECK (src/update_check.cpp). It shares src/http_get.cpp with the check. No SDL, no FFmpeg.
updater_target =
ifneq ($(filter MINGW% Windows_NT,$(shell uname)),)
  updater_target = video-compare-update$(EXE)
endif
updater_obj = src/updater/update_main.o src/updater/update_apply.o src/updater/sha256.o src/updater/zip_extract.o src/http_get.o third_party/miniz.o
# The objects the unit test of the apply step links (everything but the program's own main).
updater_lib_obj = $(filter-out src/updater/update_main.o,$(updater_obj))
MINIZ_CC ?= $(subst g++,gcc,$(CXX))

# Nothing of the apply step may be linked into video-compare.exe.
ifneq ($(filter src/updater/% third_party/miniz.o,$(obj)),)
$(error the update helper's sources belong to video-compare-update.exe only)
endif

all: $(target) $(launcher_target) $(updater_target)

ifneq ($(launcher_target),)
$(launcher_target): $(launcher_obj)
	$(CXX) $(CXXFLAGS) -municode -mwindows -static -o $@ $^ -lshell32 -lole32 -luuid -lcomdlg32 -luser32
endif

ifneq ($(updater_target),)
$(updater_target): $(updater_obj)
	$(CXX) $(CXXFLAGS) -municode -mwindows -static -o $@ $^ -lwinhttp -lcomctl32 -luser32 -lshell32

# miniz is C; it is compiled as such, without warnings (third-party code).
third_party/miniz.o: third_party/miniz.c third_party/miniz.h
	$(MINIZ_CC) -O2 -w -Ithird_party -c -o $@ $<
endif

$(target): $(obj) $(res_obj)
	$(CXX) $(EXTRA_LDFLAGS) -o $@ $^ $(LDLIBS)

# Icons are generated by scripts/Build-Icons.ps1 and committed, so this needs neither Chrome nor Python.
src/video_compare_res.o: src/video_compare.rc assets/icons/video-compare-loupe.ico assets/icons/video-compare-split.ico \
	assets/icons/video-compare-pixels.ico assets/icons/video-compare-diagonal.ico
	$(WINDRES) $< -O coff -o $@

-include $(dep) $(launcher_obj:.o=.d) $(filter %.d,$(updater_obj:.o=.d))

%.d: %.cpp
	@$(CXX) $(CXXFLAGS) $< -MM -MT $(@:.d=.o) >$@

include tests/tests.mk

# After a build: video-compare.exe has the registry code and no gathering, video-compare-shell.exe the opposite.
.PHONY: check-exe-split
check-exe-split: $(target) $(launcher_target) $(updater_target)
	sh tests/check_exe_split.sh $(target) $(launcher_target) $(updater_target)

.PHONY: clean
clean:
	# Also remove root-level objects/deps left by the pre-src/ layout.
	$(RM) $(obj) $(launcher_obj) $(res_obj) $(target) $(launcher_target) $(updater_obj) $(updater_target) $(updater_obj:.o=.d) $(dep) $(launcher_obj:.o=.d) $(test_artifacts) $(notdir $(obj)) $(notdir $(dep))

install: $(target)
	install -s $(target) $(BINDIR)
