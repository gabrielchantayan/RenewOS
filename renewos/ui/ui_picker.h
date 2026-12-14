/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "ui_shell.h"

/* Draw below the shell's status bar on the already cleared menu canvas. */
void ui_picker_draw(const ui_shell_t *sh, ui_fb_t *fb, uint16_t background,
                    uint16_t primary, uint16_t accent);
