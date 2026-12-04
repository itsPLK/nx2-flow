# SPDX-License-Identifier: GPL-2.0-or-later
#
# nx2-flow, the menu: a shelf of the games found as NUP files on the card.
#
#   make                 the program for the console (ounce-devkit): out/nx2-flow.nro
#   make preview         a PC program that renders the menu's screens from a pretend card, and
#                        the pictures themselves in out/preview/ (needs a PC g++ and Python + Pillow)
#   make nettest         a PC program that runs the file receiver with a folder for a card, to
#                        try it against a sender with no console, or against itself
#   make partstest       a PC program that checks how games kept in parts are listed and read
#                        (tools/test_parts.sh builds both, makes their pretend cards and runs them)
#   make nuptoctest      a PC program that checks the loader's holding of a NUP file's table of contents
#                        to its own size (with the sanitizers; `make nuptoctest SANITIZE=` without them)
#   make font            source/font_baked.h again (tools/bake_font.py)
#   make clean

# The PC programs and their tests build with the PC's compiler; only the console program needs devkitPro.
HOST_GOALS := clean preview nettest partstest splittest nacptest copytest diagtest healthtest lz4btest font
ifeq ($(strip $(DEVKITPRO)),)
ifneq ($(filter-out $(HOST_GOALS),$(or $(MAKECMDGOALS),all)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif
else
include $(DEVKITPRO)/libounce/switch2_rules
endif

TARGET   := nx2-flow
VERSION  := 0.7.0
OUT      := out
SOURCES  := app covers diagnostics images library nup transfer nup_health extract main_switch gpu style sound parts usb_switch pc_switch
# The rules for a NUP file kept in parts are the game loader's own header: one place for both.
PARTS    := ../loader/runtime
HEADERS  := $(wildcard source/*.h) $(PARTS)/nupparts.h $(PARTS)/nup_title.h $(PARTS)/lz4b.h $(PARTS)/nup_toc.h

ARCH     := $(SWITCH2_CPU) -mtp=soft -fPIE
DEFINES  := -D__SWITCH__ -D__SWITCH2__
LIBDIRS  := $(PORTLIBS) $(LIBNX) $(DEVKITPRO)/portlibs/switch
# (the GPU: OpenGL ES through EGL, linked in from the Switch 2 portlibs: Mesa over OunceVK. gpu.cpp)
GL       := $(DEVKITPRO)/portlibs/switch2
LIBS     := -lEGL -lGLESv2 -lglapi -ldrm_nouveau -lnx

INCLUDES := -I$(GL)/include $(foreach dir,$(LIBDIRS),-I$(dir)/include) -Isource -I$(PARTS)
# (the Switch 2 portlibs first: the Switch 1 ones have an EGL of their own, switch-mesa, which goes through nvdrv)
LIBPATHS := -L$(GL)/lib $(foreach dir,$(LIBDIRS),-L$(dir)/lib)
CXXFLAGS := -g -O2 -Wall -ffunction-sections $(ARCH) $(DEFINES) $(INCLUDES) -std=gnu++20 -fno-rtti -fno-exceptions
LDFLAGS  := -specs=$(LIBNX)/switch.specs -g $(ARCH) -Wl,-Map,$(OUT)/$(TARGET).map
TOOLS    := $(DEVKITPRO)/tools/bin
# The console's own C: a game started through kaiHEN's LayeredFS (source/lfs/, shared with nx2-layered), and the zstd that
# unpacks a NUP file's game into a folder for it (the game loader's copy).
ZSTD     := ../loader/third_party/zstd
ZSTD_C   := common/entropy_common common/error_private common/fse_decompress common/zstd_common common/xxhash \
            decompress/huf_decompress decompress/zstd_ddict decompress/zstd_decompress decompress/zstd_decompress_block
CFLAGS   := -g -O2 -Wall -ffunction-sections $(ARCH) $(DEFINES) $(INCLUDES) -std=gnu11 -DZSTD_DISABLE_ASM -DXXH_NAMESPACE=ZSTD_
# The styles' JavaScript (style/): QuickJS-ng, MIT (third_party/quickjs, its LICENSE).
QJS      := third_party/quickjs
QJS_C    := quickjs libregexp libunicode dtoa
# A USB drive (experimental): usb/, its reader, with FatFs (BSD-style, usb/fatfs/LICENSE.txt), read-only.
USB_C    := usbms usbms_hs fatfs/ff fatfs/ffunicode
OBJECTS  := $(foreach s,$(SOURCES),$(OUT)/$(s).o) $(OUT)/lfs_run.o $(foreach u,$(USB_C),$(OUT)/usb/$(u).o) $(foreach z,$(ZSTD_C),$(OUT)/zstd/$(z).o) $(foreach q,$(QJS_C),$(OUT)/qjs/$(q).o)
HEADERS  += $(wildcard source/lfs/*.h) $(wildcard source/usb/*.h)
.DEFAULT_GOAL := all

$(OUT)/extract.o: CXXFLAGS += -I$(ZSTD)
$(OUT)/style.o: CXXFLAGS += -I$(QJS)
$(OUT)/style.o: source/styles_builtin.h

# The menu's own styles, built in from styles/ (each folder's style.json and layout.js).
source/styles_builtin.h: tools/embed_styles.py $(wildcard styles/*/*)
	$(PYTHON) tools/embed_styles.py

$(OUT)/lfs_run.o: source/lfs/lfs_run.c $(wildcard source/lfs/*.h) | $(OUT)
	$(CC) $(CFLAGS) -Wno-format-truncation -c $< -o $@

$(OUT)/usb/fatfs/%.o: source/usb/fatfs/%.c source/usb/ffconf.h
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Isource/usb -w -c $< -o $@

$(OUT)/usb/%.o: source/usb/%.c $(wildcard source/usb/*.h)
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Isource/usb -Wextra -c $< -o $@

$(OUT)/qjs/%.o: $(QJS)/%.c
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -w -c $< -o $@

$(OUT)/zstd/%.o: $(ZSTD)/%.c
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -I$(ZSTD) -I$(ZSTD)/common -c $< -o $@

# The preview is built by the PC's own compiler, which is not the one the rules above set CXX to.
HOSTCXX  ?= g++
PYTHON   ?= python

.PHONY: all clean preview nettest partstest splittest nacptest copytest diagtest healthtest lz4btest nuptoctest font initest kindtest
all: $(OUT)/$(TARGET).nro

# The test of the table of contents is built with the address and undefined-behaviour sanitizers, as the C side of the loader
# reads what a card gives it: `make nuptoctest SANITIZE=` builds it without them.
SANITIZE ?= -fsanitize=address,undefined

$(OUT):
	mkdir -p $@

$(OUT)/%.o: source/%.cpp $(HEADERS) | $(OUT)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(OUT)/$(TARGET).elf: $(OBJECTS)
	$(CXX) $(LDFLAGS) $^ $(LIBPATHS) $(LIBS) -o $@

# (made again when the version here changes: the homebrew menu shows it)
$(OUT)/$(TARGET).nacp: Makefile | $(OUT)
	$(TOOLS)/nacptool --create "nx2-flow" "Olmectron" "$(VERSION)" $@

$(OUT)/$(TARGET).nro: $(OUT)/$(TARGET).elf $(OUT)/$(TARGET).nacp icon.jpg
	$(TOOLS)/elf2nro $< $@ --nacp=$(OUT)/$(TARGET).nacp --icon=icon.jpg

PREVIEW_SOURCES := preview/main.cpp source/app.cpp source/covers.cpp source/diagnostics.cpp source/images.cpp source/library.cpp source/nup.cpp source/nup_health.cpp source/style.cpp source/sound.cpp source/parts.cpp
HOSTCC   ?= gcc
PREVIEW_QJS := $(foreach q,$(QJS_C),$(OUT)/preview/qjs/$(q).o)

$(OUT)/preview/qjs/%.o: $(QJS)/%.c
	mkdir -p $(dir $@)
	$(HOSTCC) -O2 -w -c $< -o $@

$(OUT)/preview/preview$(EXE): $(PREVIEW_SOURCES) $(HEADERS) $(PREVIEW_QJS) source/styles_builtin.h
	mkdir -p $(OUT)/preview
	$(HOSTCXX) -std=gnu++20 -O2 -Wall -Isource -I$(PARTS) -I$(QJS) $(PREVIEW_SOURCES) $(PREVIEW_QJS) -o $@

preview: $(OUT)/preview/preview$(EXE)
	rm -rf $(OUT)/preview/card $(OUT)/preview/*.ppm $(OUT)/preview/*.png
	$(PYTHON) tools/make_fake_card.py $(OUT)/preview/card
	$(OUT)/preview/preview$(EXE) $(OUT)/preview/card $(OUT)/preview
	$(PYTHON) tools/ppm_to_png.py $(OUT)/preview

# The file receiver itself, as it runs on the console, with a folder for a card.
nettest:
	mkdir -p $(OUT)/preview
	$(HOSTCXX) -std=gnu++20 -O2 -Wall -Isource -I$(PARTS) preview/transfer_test.cpp source/transfer.cpp source/library.cpp source/nup.cpp source/images.cpp -o $(OUT)/preview/transfer_test$(EXE)

# The library's list of a pretend card with games in parts (tools/make_parts_card.py), checked.
partstest:
	mkdir -p $(OUT)/preview
	$(HOSTCXX) -std=gnu++20 -O2 -Wall -Isource -I$(PARTS) preview/parts_test.cpp source/library.cpp source/nup.cpp source/images.cpp -o $(OUT)/preview/parts_test$(EXE)

# Cutting a file in parts and joining them (source/parts.cpp), whole and cut short, with parts of a few bytes.
splittest:
	rm -rf $(OUT)/preview/split
	mkdir -p $(OUT)/preview/split
	$(HOSTCXX) -std=gnu++20 -O2 -Wall -pthread -Isource -I$(PARTS) preview/split_test.cpp source/parts.cpp source/nup.cpp source/images.cpp -o $(OUT)/preview/split_test$(EXE)
	$(OUT)/preview/split_test$(EXE) $(OUT)/preview/split

# Host unit tests for NACP parsing (format 0 uncompressed and FW 21.0.0+ format 1 DEFLATE).
nacptest:
	mkdir -p $(OUT)/preview
	$(HOSTCXX) -std=gnu++20 -O2 -Wall -Isource -I$(PARTS) preview/nacp_test.cpp source/nup.cpp source/images.cpp -o $(OUT)/preview/nacp_test$(EXE)

# Host unit tests for atomic CopyFolder staging and write-error rollback.
copytest:
	mkdir -p $(OUT)/preview
	$(HOSTCXX) -std=gnu++20 -O2 -Wall -Isource -I$(PARTS) preview/copy_test.cpp source/library.cpp source/nup.cpp source/images.cpp -o $(OUT)/preview/copy_test$(EXE)

# Host diagnostics and log tail viewer tests, on a PC.
ifeq ($(shell uname -s),Linux)
diagtest: DIAGTEST_FLAGS := -DFLOW_TEST_WRAP_STDIO -Wl,--wrap=fgetc,--wrap=fseek
endif
diagtest:
	mkdir -p $(OUT)/preview
	$(HOSTCXX) -std=gnu++20 -O2 -Wall -Wextra -Isource preview/diagnostics_test.cpp source/diagnostics.cpp $(DIAGTEST_FLAGS) -o $(OUT)/preview/diagnostics_test$(EXE)

# Pre-launch NUP health inspection tests, on a PC.
healthtest:
	mkdir -p $(OUT)/preview
	$(HOSTCXX) -std=gnu++20 -O2 -Wall -Wextra -Isource preview/health_test.cpp source/nup_health.cpp -o $(OUT)/preview/health_test$(EXE)

# Streaming LZ4B (NUP codec 2) decoder and LRU cache tests, on a PC.
lz4btest:
	mkdir -p $(OUT)/preview
	$(HOSTCXX) -std=gnu++20 -O2 -Wall -Wextra -pthread -I$(PARTS) preview/lz4b_test.cpp -o $(OUT)/preview/lz4b_test$(EXE)

# The loader's holding of a NUP table of contents to its own size (../loader/runtime/nup_toc.h), on a PC. With the sanitizers
# as they are by default, or without: `make nuptoctest SANITIZE=`.
nuptoctest:
	mkdir -p $(OUT)/preview
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra $(SANITIZE) -I$(PARTS) preview/nup_toc_test.c -o $(OUT)/preview/nup_toc_test$(EXE)

# Host unit tests for kaiHEN's config (kaihen.ini [layeredfs] enabled + the layeredfs/disabled marker fall-back).
initest:
	mkdir -p $(OUT)/preview
	$(HOSTCXX) -std=gnu++20 -O2 -Wall -Wextra -Isource preview/kaihen_ini_test.cpp -o $(OUT)/preview/kaihen_ini_test$(EXE)
	$(OUT)/preview/kaihen_ini_test$(EXE)

# Host unit tests for ClassifyKind (a game's kind from its program id, not its first word).
kindtest:
	mkdir -p $(OUT)/preview
	$(HOSTCXX) -std=gnu++20 -O2 -Wall -Wextra -Isource preview/kind_test.cpp -o $(OUT)/preview/kind_test$(EXE)
	$(OUT)/preview/kind_test$(EXE)

font:
	$(PYTHON) tools/bake_font.py

clean:
	rm -rf $(OUT)
