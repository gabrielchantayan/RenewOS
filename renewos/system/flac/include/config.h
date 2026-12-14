/* SPDX-License-Identifier: GPL-3.0-only */

/* arm.S takes its return macros from Rockbox's firmware/export/config.h.
 * Rockbox is GPL-2.0-or-later; this version is GPL-3.0-only.
 * On ARMv5 a load into pc returns to Thumb callers too. */
#include "codeclib.h"

#ifdef __ASSEMBLER__
.macro ldmpc cond="", order="ia", regs
    ldm\order\cond sp!, { \regs, pc }
.endm
.macro ldrpc cond=""
    ldr\cond pc, [sp], #4
.endm
#endif
