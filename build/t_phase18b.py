#!/usr/bin/env python3
"""t_phase18b.py - Phase 18b acceptance: step-by-step installer.

Walks the wizard the way a user would (ENTER through Welcome / License / Disk
/ Options / Confirm, then Install), waits for the volume to be written, and
checks two things:

  * the installer returns to a working shell (not stuck on the graphics panel)
  * rebooting the same disk now finds an installed system and shows the
    chooser instead of the setup wizard
"""
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
os.environ['QRUN_ISO'] = '1'

import qrun                                        # noqa: E402
from testlib import Results                        # noqa: E402

QEMU_IMG = r'F:\Tools\qemu\qemu-img.exe'
BLANK = os.path.join(HERE, 'blank.img')


def fresh_blank():
    if os.path.exists(BLANK):
        os.remove(BLANK)
    subprocess.run([QEMU_IMG, 'create', '-f', 'raw', BLANK, '64M'],
                   capture_output=True, check=True)


def start():
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    os.environ['QRUN_IMAGE'] = os.path.join(ROOT, 'catos.iso')
    os.environ['QRUN_DRIVE'] = '-drive file=%s,format=raw,if=ide' % BLANK
    qrun.start()


def wait_text(marker, timeout=120):
    for _ in range(timeout):
        if marker in qrun.read_screen():
            return True
        time.sleep(1)
    return False


def main():
    r = Results('phase18b')
    fresh_blank()
    start()

    r.check('empty disk -> setup screen',
            wait_text('No installed CatOS was found'), 'setup entry shown')

    qrun.type_cmd('')                  # ENTER -> graphics installer
    time.sleep(4)

    # Walk the wizard: Next x4 then Install.
    for _ in range(5):
        qrun.type_cmd('')
        time.sleep(1.8)
    time.sleep(30)                     # format + copy

    qrun.type_cmd('')                  # Done -> back to shell
    time.sleep(5)

    # The shell prompt is not re-printed after leaving the installer, so a
    # real command is the reliable liveness check.  Send a harmless ENTER
    # first: it absorbs any leftover key state from the graphics mode.
    qrun.type_cmd('')
    time.sleep(1)
    qrun.type_cmd('disk')
    time.sleep(2.5)
    scr = qrun.read_screen()
    r.contains(scr, 'hd0', 'installer returned to a working shell')
    # `disk` reports the partition table, not the volume label; FAT32 here
    # proves the installer formatted it.  The label itself is proven by the
    # reboot step below (the chooser only lists tagged volumes).
    r.contains(scr, 'FAT32', 'the installer formatted the volume')

    # Same disk, cold boot: the chooser must appear instead of setup.
    start()
    ok = wait_text('Boot Menu')
    r.check('reboot finds an installed system', ok, qrun.read_screen()[-250:])
    menu = qrun.read_screen()
    r.contains(menu, 'CatOS Setup', 'boot menu offers CatOS Setup')
    r.contains(menu, 'v0.20', 'installed version is shown as 0.20')

    # Move down to the Setup entry and open it: the confirm page must appear,
    # and ESC must return to the menu rather than dropping to the shell.
    qrun.mon(['sendkey down'], 0.4)
    time.sleep(0.6)
    qrun.type_cmd('')
    time.sleep(1.2)
    scr = qrun.read_screen()
    r.contains(scr, 'reinstall or repair', 'Setup entry opens its confirm page')
    qrun.mon(['sendkey esc'], 0.4)
    time.sleep(1.0)
    r.contains(qrun.read_screen(), 'Boot Menu', 'ESC returns to the menu')

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    os.environ.pop('QRUN_IMAGE', None)
    os.environ.pop('QRUN_DRIVE', None)
    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
