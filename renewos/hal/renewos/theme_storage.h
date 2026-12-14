/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "ui_shell.h"

int theme_open(ui_shell_t *sh);
void theme_close(ui_shell_t *sh);
int theme_save(const ui_shell_t *sh);
int theme_prepare(ui_shell_t *sh);
