# SPDX-License-Identifier: GPL-3.0-only
main_SOURCES := main.c
# Rockbox's LPC filters, Rice decoder and decorrelation, written in ARM assembly; the frame CRC-16
# runs over every byte of a frame (crc16.c says why ARM).
main_ARM_SOURCES := libffmpegFLAC/arm.S crc16.c flac.c libffmpegFLAC/decoder.c
EXTRA_CFLAGS := -Iinclude -IlibffmpegFLAC
include $(or $(SDK),$(error set SDK to an unpacked RVX SDK))/rv.mk

$(OUT)/crc16-table.h: crc16-table.py | $(OUT)
	$(PYTHON) $< > $@.new && mv $@.new $@

$(OUT)/main-arm/crc16.c.o: ARM_CFLAGS += -I$(OUT) -O2
$(OUT)/main-arm/crc16.c.o: $(OUT)/crc16-table.h Makefile

$(OUT)/main-arm/flac.c.o $(OUT)/main-arm/libffmpegFLAC/decoder.c.o: ARM_CFLAGS += -O2
$(OUT)/main-arm/flac.c.o $(OUT)/main-arm/libffmpegFLAC/decoder.c.o: Makefile
