/* SPDX-License-Identifier: GPL-3.0-only */
#include "rvx/internal.h"
#include "rvx/runtime.h"
#include "rvx/text.h"
#include "rvx/boot_console.h"
#include "rvx/rockbox_music_tree.h"
#include "osos-2.0.5.h"

/* The resident preferences hook enters once. Register hooks here, never
 * construct an unpublished native UI service. The shell waits for layout. */
void cfw_rvx_boot(const void *preferences)
{
    static int started;
    if (started)
        return;
    started = 1;
    const u32 keys = *(volatile u32 *)(ADDR_WheelState + WheelState_buttons);
    const int safe = (keys & WheelButton_Previous) != 0;
    rvx_boot_log("RenewOS: CORE START");
    rvx_text_boot(preferences);
    rvx_memory_bind();
    rvx_artwork_bind();
    rvx_disk_bind();

    if (safe && (keys & WheelButton_Next)) {
        rvx_boot_log("RenewOS: MINIMAL RECOVERY");
    } else if (renew_system_start()) {
        rvx_prepare_media_folders();
        if (rvx_shared_paths_bind())
            rvx_shared_library_bind();
        /* Optional native menu and audio hooks need to be registered before
         * the first layout. They cannot satisfy a required system import. */
        if (safe)
            rvx_boot_log("RenewOS: SAFE MODE, NO EXTENSIONS");
        else
            renew_extensions_start();
    } else {
        rvx_boot_log("RenewOS: SYSTEM UNAVAILABLE; REPAIR REQUIRED");
    }
    rvx_usb_mode_bind();
    rvx_install_menus();
    rvx_indicators_bind();
    rvx_boot_log("RenewOS: CORE READY");
    rvx_boot_log_flush();
}
