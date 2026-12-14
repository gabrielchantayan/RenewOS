/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "rv_panel.h"

/* UI task. Only open and explicit panel actions read packages. */
void style_open(void);
void style_close(void);
int panel_style(struct rv_panel *p, int event, int arg);

/* High Contrast bypasses imported colors. The shell derives the remaining
 * colors exactly as for built-in accents, using the effective light mode. */
int style_palette(int light, uint16_t *background, uint16_t *accent);
void style_reset_palette(void);
void style_reset(void);
