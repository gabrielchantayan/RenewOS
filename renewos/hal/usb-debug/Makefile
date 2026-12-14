# SPDX-License-Identifier: GPL-3.0-only
# make SDK=/path/to/rvx-sdk            the extension
# make SDK=/path/to/rvx-sdk MAILBOX=1  emulator test build; never install it on a device
SDK ?= $(abspath ../../../rvx-sdk)
main_SOURCES := main.c files.c events.c
ifeq ($(MAILBOX),1)
EXTRA_CFLAGS += -DUSB_DEBUG_MAILBOX
endif
include $(SDK)/rv.mk
