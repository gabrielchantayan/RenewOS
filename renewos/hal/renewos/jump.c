/* SPDX-License-Identifier: GPL-3.0-only */
#include "jump.h"
#include "browse.h"

void jump_start(struct jump_hold *hold, int dir, uint32_t physical_bit, uint32_t now_us)
{
    *hold = (struct jump_hold){dir, physical_bit, now_us, 300000};
}

void jump_cancel(struct jump_hold *hold)
{
    hold->dir = 0;
}

int jump_tick(struct jump_hold *hold, uint32_t physical_mask, uint32_t now_us)
{
    if (!hold->dir) return 0;
    if (!(physical_mask & hold->bit)) {
        jump_cancel(hold);
        return 0;
    }
    if (now_us - hold->since_us < hold->delay_us) return 0;
    hold->since_us = now_us;
    if (hold->delay_us == 300000) hold->delay_us = 160000;
    else if (hold->delay_us > 50000) hold->delay_us -= 10000;
    return hold->dir;
}

int browse_can_jump(const ui_shell_t *sh)
{
    return ui_browse_index(sh).count != 0;
}

int browse_jump(ui_shell_t *sh, int dir)
{
    ui_index_t list = ui_browse_index(sh);
    if (!list.count || !dir) return 0;
    return ui_shell_adjust(sh, browse_group_delta(sh, list, dir));
}
