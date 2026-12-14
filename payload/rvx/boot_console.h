/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

/* Live on-screen scrolling boot console drawn directly over the LCD panel
 * (while DisplayPipe layers are off) or the active DisplayPipe DRAM layer
 * (once DisplayPipe is active), plus an in-RAM transcript flushed to
 * /Reprise/boot_stage.txt at key stages. The first prepared layout closes
 * the console before handing the display to the UI. */
void rvx_boot_log(const char *msg);
void rvx_boot_log_u32(const char *prefix, uint32_t value);
void rvx_boot_log_str(const char *prefix, const char *arg);
void rvx_boot_log_pair(const char *prefix, uint32_t a, uint32_t b);
void rvx_boot_log_flush(void);
int rvx_boot_log_active(void);
void rvx_boot_log_hook(const char *pkg_id, uint32_t site, int enter);
/* Last milestone snapshot. Subsequent messages are RAM-only, hooks silent. */
void rvx_boot_log_done(void);
