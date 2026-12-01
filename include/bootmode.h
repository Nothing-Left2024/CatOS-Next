#ifndef BOOTMODE_H
#define BOOTMODE_H

#include <stdint.h>

/* Phase 18: boot mode dispatch.
 *
 * GRUB passes `catos_mode=<name>` on the multiboot command line.  Four modes:
 *
 *   auto   - on CD: no installed system -> setup wizard, installed -> menu
 *   setup  - go straight to the installer
 *   boot   - go straight to the installed-system chooser
 *   live   - no setup screen, straight to the shell (developer / rescue)
 *
 * The hard-disk stage1/stage2 chain passes `boot`, so a disk boot always
 * shows the chooser even when only one version is installed.
 */

typedef enum {
    BOOT_MODE_LIVE = 0,
    BOOT_MODE_SETUP,
    BOOT_MODE_BOOT,
    BOOT_MODE_AUTO
} boot_mode_t;

/* Called early in kernel_main, while the multiboot info block is still
 * untouched.  No cmdline / unknown value => AUTO. */
void         bootmode_parse(uint32_t mb_info);
boot_mode_t  bootmode_get(void);
const char  *bootmode_name(void);

/* Both return to the caller; kernel_main then decides whether to drop into
 * the shell (it always does for now, so a cancelled setup is recoverable). */
void         bootmode_setup_wizard(void);
void         bootmode_boot_menu(void);

#endif
