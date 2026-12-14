# SPDX-License-Identifier: GPL-3.0-only
ROOT := $(abspath ../../..)
OUT ?= build
CODEC_DIR ?= $(ROOT)/build/renew-ui/Native-FLAC-Source/extensions/codec
ROCK := $(ROOT)/vendor/rockbox
RB := $(ROCK)/lib/rbcodec/codecs
TLSF := $(ROCK)/lib/tlsf/src
LIBRARY_PATH := $(abspath $(CODEC_DIR)/..)

# Compile the pinned decoder lists, minus the file readers and Rockbox heap.
# vpath keeps all objects below OUT rather than beside the vendored sources.
sources = $(addprefix $(1)/,$(shell grep -E '^[a-zA-Z0-9_/]+\.c$$' $(RB)/$(1)/SOURCES))
opus := $(filter-out libopus/ogg/% libopus/opus_header.c,$(call sources,libopus))
tremor := $(filter-out libtremor/framing.c libtremor/vorbisfile.c libtremor/ctype.c \
    libtremor/oggmalloc.c,$(call sources,libtremor))
tremor += lib/fft-ffmpeg.c lib/mdct.c lib/mdct_lookup.c tlsf.c
vpath %.c $(RB) $(TLSF)
# Apply the bounds checks to disposable build copies, never the submodule.
checked := codebook.c sharedbook.c floor1.c
tremor := $(filter-out $(addprefix libtremor/,$(checked)),$(tremor)) $(addprefix checked/,$(checked))
vpath checked/%.c $(OUT)
$(addprefix $(OUT)/checked/,$(checked)): $(OUT)/checked/.patched
$(OUT)/checked/.patched: tremor.patch $(addprefix $(RB)/libtremor/,$(checked))
	mkdir -p $(@D)
	cp $(filter %.c,$^) $(@D)
	patch -s -F 0 -d $(@D) -p1 < $<
	touch $@

COMMON := -Iinclude -I$(ROOT)/payload/rvx -I$(RB) -I$(TLSF)
VENDOR := -std=gnu11 -O2 -ffunction-sections -fdata-sections -fno-strict-aliasing -fwrapv
OPUS := -I$(RB)/libopus -I$(RB)/libopus/celt -I$(RB)/libopus/silk -include include/opus_port.h
VORBIS := -I$(RB)/lib -I$(RB)/libtremor -I$(RB)/.. -include include/codecs.h
ifeq ($(MAKECMDGOALS),host)
vpath %.c $(CODEC_DIR)
HOSTFLAGS := $(COMMON) -I$(SDK) -I$(CODEC_DIR) -I$(RB)/lib $(VENDOR) -O1 $(SANITIZE)
host_objs = $(addprefix $(OUT)/host/,$(addsuffix .o,$(1)))
HOST_OBJECTS := $(call host_objs,tests/player.c framer.c decode.c convert.c $(opus) $(tremor))
$(call host_objs,$(opus)): HOSTFLAGS := $(filter-out -I$(RB)/lib,$(HOSTFLAGS)) $(OPUS)
$(call host_objs,$(tremor)): HOSTFLAGS += $(VORBIS)
$(OUT)/host/tlsf.c.o: HOSTFLAGS += -include unistd.h
$(OUT)/host/%.o: % Makefile
	@mkdir -p $(dir $@)
	$(CC) $(HOSTFLAGS) -MMD -MP -c $< -o $@
-include $(HOST_OBJECTS:.o=.d)
host: $(HOST_OBJECTS)
	$(CC) $(SANITIZE) $^ -lm -o $(OUT)/player
.PHONY: host
else
main_SOURCES := main.c framer.c
main_ARM_SOURCES := decode.c $(opus) $(tremor)
EXTRA_CFLAGS := $(COMMON)
include $(or $(SDK),$(error set SDK to an unpacked RVX SDK))/rv.mk

# The SDK is freestanding. Only the vendor objects see Rockbox's C headers.
vendor_objs = $(addprefix $(OUT)/main-arm/,$(addsuffix .o,$(1)))
$(call vendor_objs,$(opus) $(tremor)): ARM_CFLAGS += $(VENDOR) \
    -I$(ROCK)/firmware/libc/include -idirafter $(ROCK)/firmware/include \
    -Wno-unused-parameter -Wno-sign-compare
$(call vendor_objs,$(opus)): ARM_CFLAGS += $(OPUS) -DOPUS_ARM_INLINE_EDSP
$(call vendor_objs,$(tremor)): ARM_CFLAGS += $(VORBIS) -DCPU_ARM -DARM_ARCH=5
$(OUT)/main-arm/tlsf.c.o: ARM_CFLAGS += -include include/tlsf_port.h
$(OUT)/main-arm/decode.c.o: ARM_CFLAGS += -fno-strict-aliasing -I$(RB)/lib -I$(ROCK)/firmware/libc/include \
    -idirafter $(ROCK)/firmware/include
$(main_OBJECTS): Makefile
endif
