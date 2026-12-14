# SPDX-License-Identifier: GPL-3.0-only
EXTRA_CFLAGS := -DDSP_ARM_CASCADE
main_SOURCES := main.c math.c filter.c
# ARM926 long multiplies and multiply-accumulates in the sample loops.
main_ARM_SOURCES := cascade.c cascade_arm.S limiter.c
include $(or $(SDK),$(error set SDK to an unpacked RVX SDK))/rv.mk
