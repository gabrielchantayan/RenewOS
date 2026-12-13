# SPDX-License-Identifier: GPL-3.0-only

VPATH := ../../boot ../../ui ../../lib ../../usb

main_SOURCES := \
	main.c \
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
	ui_wheel.c \
	renew_db.c \
	art_worker.c

EXTRA_CFLAGS := \
	-I. \
	-I../../boot \
	-I../../ui \
	-I../../lib \
	-I../../usb \
	-I../../generated \
	-ffunction-sections \
	-fdata-sections

SDK := $(abspath ../../../rvx-sdk)
include $(SDK)/rv.mk

$(OUT)/ui_locale.inc: ../../ui/gen_locale.py ../../ui/native_strings.toml \
	$(SDK)/translations.py translations/en.toml | $(OUT)
	PYTHONPATH=$(SDK) $(PYTHON) $< > $@.new && mv $@.new $@

$(OUT)/main/ui_locale.c.o: $(OUT)/ui_locale.inc
$(OUT)/main/ui_locale.c.o: CFLAGS += -I$(OUT) -DRENEW_RVX
