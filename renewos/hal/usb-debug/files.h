/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

#define FILE_TRANSFER 4096u
#define FILE_STATUS_BYTES 12u

/* FILE_DATA OUT starts a session with wIndex = nonzero host nonce, wValue 0
 * (read: path) or 2 (write: LE32 size, FNV-1a, path). Subsequent OUT chunks
 * use value 1. FILE_CMD 3 commits, 4 aborts, 8 closes a reader, 9 retires an
 * identical bootstrap, 0x8000 | n reads the next n bytes for FILE_DATA IN.
 * Poll FILE_STATUS IN {state, error, size on read-open or cumulative bytes}
 * after each OUT. The nonce also guards replies after a cable disconnect. */
uint8_t *files_buffer(void);
int files_active(void);
int files_accept(uint16_t kind, uint16_t nonce, uint32_t bytes);
int files_receive(uint16_t kind, uint16_t nonce, uint32_t bytes, int complete);
int files_command(uint16_t command, uint16_t nonce);
uint8_t *files_status(uint16_t nonce);
uint8_t *files_reply(uint16_t nonce, uint32_t bytes);

/* UI task only. */
void files_apply(int allowed);
void files_expire(void);
void files_stop(void);
