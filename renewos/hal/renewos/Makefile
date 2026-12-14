# SPDX-License-Identifier: GPL-3.0-only

VPATH := ../../boot ../../ui ../../lib ../../usb

main_SOURCES := \
	main.c \
	chapters.c \
	book.c \
	spoken.c \
	jump.c \
	rate.c \
	panel_music.c \
	tag_reader.c \
	listening.c \
	search.c \
	sets.c \
	sound.c \
	style.c \
	theme_storage.c \
	words.c \
	panel_basics.c \
	panel_clock.c \
	panel_device.c \
	panel_volume.c \
	browse.c \
	player.c \
	catalog.c \
	catalog_art.c \
	boot_diag.c \
	ui_draw.c \
	ui_font.c \
	ui_locale.c \
	ui_shell.c \
	ui_theme.c \
	ui_picker.c \
	ui_wheel.c \
	renew_db.c \
	art_worker.c

cjk_SOURCES := ui_font_cjk.c

EXTRA_CFLAGS := \
	-DRV_LIBC_ARM \
	-I. \
	-I../../boot \
	-I../../ui \
	-I../../lib \
	-I../../usb \
	-I../../generated \
	-ffunction-sections \
	-fdata-sections

SYSTEM := 1
SYSTEM_ENTRY := renew_system_entry
SDK := $(abspath ../../../rvx-sdk)
include $(SDK)/rv.mk

$(OUT)/ui_locale.inc: ../../ui/gen_locale.py ../../ui/native_strings.toml \
	$(SDK)/translations.py translations/en.toml | $(OUT)
	PYTHONPATH=$(SDK) $(PYTHON) $< > $@.new && mv $@.new $@

THEMES := ../../../showcase/themes/studio
build/scenery.bin: ../../../tools/theme_catalog.py $(THEMES)/catalog.js $(wildcard $(THEMES)/images/*.webp)
	$(PYTHON) $< --scenery $@

$(OUT)/theme_data.inc: ../../../tools/theme_catalog.py $(THEMES)/catalog.js | $(OUT)
	$(PYTHON) $< --header $@

$(OUT)/main/ui_theme.c.o: $(OUT)/theme_data.inc
$(OUT)/main/ui_theme.c.o: CFLAGS += -I$(OUT)

$(OUT)/main/ui_locale.c.o: $(OUT)/ui_locale.inc
$(OUT)/main/ui_locale.c.o: CFLAGS += -I$(OUT) -DRENEW_DEVICE_SHELL
$(OUT)/main/main.c.o $(OUT)/main/ui_font.c.o $(OUT)/main/ui_shell.c.o: CFLAGS += -DRENEW_DEVICE_SHELL
