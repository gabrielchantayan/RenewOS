# SPDX-License-Identifier: GPL-3.0-only
# Unified build, strict-UBSan test, Figma simulator, ABI gate, and ARM926EJ-S
# freestanding cross-compilation entry point for RenewOS.

ROOT := $(abspath ..)
CC ?= cc
PYTHON ?= python3.11
ARM_PREFIX ?= $(ROOT)/.build/renew-arm-toolchain/bin/arm-elf-eabi-
ARM_CC := $(ARM_PREFIX)gcc
ARM_SIZE := $(ARM_PREFIX)size
ARM_NM := $(ARM_PREFIX)nm

HOST_CFLAGS := -std=c11 -O2 -g -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=all -I$(ROOT)/rvx-sdk
ARM_CFLAGS := -mcpu=arm926ej-s -mthumb -mthumb-interwork -Os -std=c11 -ffreestanding \
              -fno-builtin -fno-common -Wall -Wextra -Werror -I$(ROOT)/rvx-sdk

OUT := build
ARM_OBJS := \
	$(OUT)/arm/boot_diag.o \
	$(OUT)/arm/ui_draw.o \
	$(OUT)/arm/ui_font.o \
	$(OUT)/arm/ui_shell.o \
	$(OUT)/arm/ui_wheel.o \
	$(OUT)/arm/renew_db.o \
	$(OUT)/arm/art_worker.o \
	$(OUT)/arm/usb_msc.o \
	$(OUT)/arm/usb_debug_proto.o
.PHONY: all check abi test db-scanner sim arm system font font-cjk symbols clean

all: check

font: sim/gen_font_coretext.m font-cjk | $(OUT)/host
	$(CC) -O2 -framework CoreText -framework CoreGraphics -framework Foundation $< -o $(OUT)/host/gen_font_coretext
	./$(OUT)/host/gen_font_coretext

font-cjk: sim/gen_font_cjk.py
	$(PYTHON) $<

symbols: sim/gen_symbols.m | $(OUT)/host
	$(CC) -O2 -framework AppKit $< -o $(OUT)/host/gen_symbols
	./$(OUT)/host/gen_symbols

check: abi test db-scanner sim arm system
	@echo "=== RenewOS: ALL CHECKS PASSED ==="

abi:
	$(PYTHON) $(ROOT)/tools/audit_osos_abi.py --generate generated/osos_veneers.h

$(OUT)/host $(OUT)/arm:
	@mkdir -p $@

$(OUT)/host/test_boot_diag: boot/boot_diag.c boot/tests/test_boot_diag.c | $(OUT)/host
	$(CC) $(HOST_CFLAGS) -Iboot $^ -o $@

$(OUT)/host/test_renew_db: lib/renew_db.c lib/tests/test_renew_db.c generated/path_pairs.inc | $(OUT)/host
	$(CC) $(HOST_CFLAGS) -Ilib $(filter %.c,$^) -o $@

$(OUT)/host/test_art_worker: lib/art_worker.c lib/tests/test_art_worker.c | $(OUT)/host
	$(CC) $(HOST_CFLAGS) -Ilib $^ -o $@

$(OUT)/host/test_usb: usb/usb_msc.c usb/usb_debug_proto.c usb/tests/test_usb.c \
	usb/debug_path.h ../payload/usb_mode_policy.h ../payload/usb_disk.h | $(OUT)/host
	$(CC) $(HOST_CFLAGS) -Iusb $(filter %.c,$^) -o $@

FONT_INPUTS := ui/ui_font_data.h ui/ui_cjk_data.h ui/ui_arabic.h ui/ui_font.h ui/ui_font_cjk.h

TAG_TESTS := $(OUT)/host/test_words $(OUT)/host/test_chapters $(OUT)/host/sound_host
BROWSE_TESTS := $(OUT)/host/test_search $(OUT)/host/test_listening $(OUT)/host/test_spoken
MUSIC_TESTS := $(TAG_TESTS) $(BROWSE_TESTS)
$(MUSIC_TESTS): HOST_CFLAGS += -Iui -Ilib -Ihal/renewos -Igenerated
$(MUSIC_TESTS): hal/renewos/music_tools.h hal/renewos/player.h hal/renewos/renew_system.h ui/ui_shell.h | $(OUT)/host
	$(CC) $(HOST_CFLAGS) $(filter-out $(INCLUDED),$(filter %.c,$^)) -o $@

$(TAG_TESTS): hal/renewos/tag_reader.c hal/renewos/tag_reader.h
$(BROWSE_TESTS): hal/renewos/browse.c lib/renew_db.c lib/art_worker.c generated/path_pairs.inc
$(OUT)/host/test_words: tests/test_words.c hal/renewos/words.c ui/ui_font.c $(FONT_INPUTS)
$(OUT)/host/test_chapters: tests/test_chapters.c hal/renewos/chapters.c hal/renewos/spoken.h \
	hal/renewos/book.c hal/renewos/progress.h
$(OUT)/host/test_spoken: tests/test_spoken.c hal/renewos/spoken.c hal/renewos/spoken.h \
	hal/renewos/progress.h hal/renewos/chapters.c hal/renewos/tag_reader.c hal/renewos/tag_reader.h \
	../rvx-sdk/rv_libc.c
$(OUT)/host/test_spoken: HOST_CFLAGS += -fno-builtin
$(OUT)/host/test_search: tests/test_search.c hal/renewos/search.c
$(OUT)/host/test_search $(OUT)/host/test_chapters: ../rvx-sdk/rv_libc.c
$(OUT)/host/test_search $(OUT)/host/test_chapters: HOST_CFLAGS += -fno-builtin
$(OUT)/host/sound_host: tests/sound_host.c hal/renewos/sound.c hal/renewos/rate.c hal/renewos/rate.h
$(OUT)/host/sound_host: INCLUDED := hal/renewos/sound.c hal/renewos/rate.c
$(OUT)/host/test_listening: tests/test_listening.c hal/renewos/listening.c hal/renewos/progress.h hal/renewos/spoken.h
$(OUT)/host/test_listening: INCLUDED := hal/renewos/listening.c

$(OUT)/host/test_ui_font_module: HOST_CFLAGS += -DRENEW_DEVICE_SHELL -Ihal/renewos
$(OUT)/host/test_ui_font_module: hal/renewos/renew_system.h ui/ui_font_cjk.c
$(OUT)/host/test_ui_font $(OUT)/host/test_ui_font_module: ui/ui_font.c tests/test_ui_font.c $(FONT_INPUTS) | $(OUT)/host
	$(CC) $(HOST_CFLAGS) -Iui $(filter %.c,$^) -o $@

$(OUT)/host/ui_locale.inc: ui/gen_locale.py ui/native_strings.toml ../rvx-sdk/translations.py \
	$(wildcard hal/renewos/translations/*.toml) | $(OUT)/host
	PYTHONPATH=$(ROOT)/rvx-sdk $(PYTHON) -B $< --host > $@.new && mv $@.new $@

SHELL_TARGETS := $(OUT)/host/test_integration $(OUT)/host/test_jump $(OUT)/host/sim_main
$(SHELL_TARGETS) $(OUT)/arm/ui_shell.o: ui/ui_symbols.h ui/ui_shell.h ui/ui_settings.h ui/ui_wheel.h ui/ui_locale.h
$(OUT)/host/theme_data.inc: ../tools/theme_catalog.py ../showcase/themes/studio/catalog.js | $(OUT)/host
	$(PYTHON) $< --header $@

$(SHELL_TARGETS): ui/ui_wheel.c ui/ui_locale.c $(OUT)/host/ui_locale.inc ui/ui_theme.c ui/ui_theme.h \
	ui/ui_picker.c ui/ui_picker.h $(OUT)/host/theme_data.inc
$(SHELL_TARGETS): HOST_CFLAGS += -I$(OUT)/host

$(OUT)/host/test_ui_wheel: tests/test_ui_wheel.c ui/ui_wheel.c ui/ui_wheel.h | $(OUT)/host
	$(CC) $(HOST_CFLAGS) -Iui $(filter %.c,$^) -o $@

$(OUT)/host/test_jump $(OUT)/host/test_integration: hal/renewos/renew_system.h
$(OUT)/host/test_jump: generated/path_pairs.inc $(FONT_INPUTS) hal/renewos/browse.h \
	hal/renewos/jump.c hal/renewos/jump.h hal/renewos/browse.c tests/test_jump.c \
	ui/ui_draw.c ui/ui_font.c ui/ui_shell.c lib/renew_db.c lib/art_worker.c | $(OUT)/host
	$(CC) $(HOST_CFLAGS) -Iui -Ilib -Ihal/renewos $(filter %.c,$^) -o $@

$(OUT)/host/test_integration: generated/path_pairs.inc $(FONT_INPUTS) hal/renewos/display.h \
	hal/renewos/browse.h hal/renewos/volume.h ../rvx-sdk/rv_library_sorting.h \
	boot/boot_diag.c \
	ui/ui_draw.c ui/ui_font.c ui/ui_shell.c \
	lib/renew_db.c lib/art_worker.c \
	usb/usb_msc.c usb/usb_debug_proto.c usb/debug_path.h \
	hal/renewos/browse.c tests/test_integration.c | $(OUT)/host
	$(CC) $(HOST_CFLAGS) -Iboot -Iui -Ilib -Iusb -Ihal/renewos $(filter %.c,$^) -o $@

$(OUT)/host/sim_main: ui/ui_draw.c ui/ui_font.c ui/ui_shell.c sim/sim_main.c $(FONT_INPUTS) | $(OUT)/host
	$(CC) $(HOST_CFLAGS) -Iui $(filter %.c,$^) -o $@

test: $(OUT)/host/test_boot_diag $(OUT)/host/test_renew_db $(OUT)/host/test_art_worker \
      $(OUT)/host/test_usb $(OUT)/host/test_integration $(OUT)/host/test_ui_font \
      $(OUT)/host/test_ui_font_module $(OUT)/host/test_ui_wheel $(OUT)/host/test_jump $(MUSIC_TESTS)
	./$(OUT)/host/test_ui_wheel
	./$(OUT)/host/test_jump
	@set -e; for t in $(MUSIC_TESTS); do ./$$t; done
	./$(OUT)/host/test_ui_font
	./$(OUT)/host/test_ui_font_module
	./$(OUT)/host/test_boot_diag
	./$(OUT)/host/test_renew_db
	./$(OUT)/host/test_art_worker
	./$(OUT)/host/test_usb
	./$(OUT)/host/test_integration

sim: $(OUT)/host/sim_main
	@mkdir -p sim/renders
	./$(OUT)/host/sim_main sim/renders

$(OUT)/arm/boot_diag.o: boot/boot_diag.c boot/boot_diag.h | $(OUT)/arm
	$(ARM_CC) $(ARM_CFLAGS) -Iboot -c $< -o $@

$(OUT)/arm/ui_draw.o: ui/ui_draw.c ui/ui_draw.h ui/ui_figma_spec.h | $(OUT)/arm
	$(ARM_CC) $(ARM_CFLAGS) -Iui -c $< -o $@

$(OUT)/arm/ui_font.o: ui/ui_font.c ui/ui_font.h $(FONT_INPUTS) ui/ui_draw.h | $(OUT)/arm
	$(ARM_CC) $(ARM_CFLAGS) -Iui -c $< -o $@

$(OUT)/arm/ui_wheel.o: ui/ui_wheel.c ui/ui_wheel.h | $(OUT)/arm
	$(ARM_CC) $(ARM_CFLAGS) -Iui -c $< -o $@

$(OUT)/arm/ui_shell.o: ui/ui_shell.c ui/ui_shell.h ui/ui_draw.h ui/ui_font.h ui/ui_figma_spec.h | $(OUT)/arm
	$(ARM_CC) $(ARM_CFLAGS) -Iui -c $< -o $@

$(OUT)/arm/renew_db.o: lib/renew_db.c lib/renew_db.h generated/path_pairs.inc | $(OUT)/arm
	$(ARM_CC) $(ARM_CFLAGS) -Ilib -c $< -o $@

$(OUT)/arm/art_worker.o: lib/art_worker.c lib/art_worker.h | $(OUT)/arm
	$(ARM_CC) $(ARM_CFLAGS) -Ilib -c $< -o $@

$(OUT)/arm/usb_msc.o: usb/usb_msc.c usb/usb_msc.h | $(OUT)/arm
	$(ARM_CC) $(ARM_CFLAGS) -Iusb -c $< -o $@

$(OUT)/arm/usb_debug_proto.o: usb/usb_debug_proto.c usb/usb_debug_proto.h usb/debug_path.h | $(OUT)/arm
	$(ARM_CC) $(ARM_CFLAGS) -Iusb -c $< -o $@

arm: $(ARM_OBJS)
	$(ARM_SIZE) $(ARM_OBJS)

db-scanner:
	$(PYTHON) tests/test_build_renew_db.py
	$(PYTHON) tests/test_build_renew_style.py

system: abi | $(OUT)/arm
	$(MAKE) -C hal/renewos CROSS_COMPILE=$(ARM_PREFIX) PYTHON=$(PYTHON)
	$(MAKE) -C hal/usb-debug CROSS_COMPILE=$(ARM_PREFIX) PYTHON=$(PYTHON)
	$(ARM_SIZE) hal/renewos/build/main.elf hal/usb-debug/build/main.elf
	$(ARM_PREFIX)objdump -r hal/renewos/build/main.elf hal/usb-debug/build/main.elf > $(OUT)/native.relocs
	@awk '/^#define OSOS_NEEDS_ARM_VENEER_/ { sub(/^OSOS_NEEDS_ARM_VENEER_/, "", $$2); unsafe[$$2]=1 } \
	      $$2 ~ /^R_ARM_/ && $$3 in unsafe { print "Use ARM veneer for " $$3; failed=1 } \
	      END { exit failed }' generated/osos_veneers.h $(OUT)/native.relocs

clean:
	rm -rf $(OUT)
	$(MAKE) -C hal/renewos clean
	$(MAKE) -C hal/usb-debug clean
