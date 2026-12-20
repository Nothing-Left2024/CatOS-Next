#!/usr/bin/env python3
"""t_phase18.py - Phase 18 acceptance: boot mode dispatch.

  1. dev.iso passes catos_mode=live -> straight to shell, no setup screen
     (this is what every other regression test relies on).
  2. release catos.iso passes catos_mode=auto -> with an installed volume
     present it shows the boot chooser, then boots on ENTER.
  3. dmesg records which mode was selected.
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
os.environ['QRUN_ISO'] = '1'

import qrun                                        # noqa: E402
from testlib import Results                        # noqa: E402


def boot(image, confirm=False):
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    os.environ['QRUN_IMAGE'] = os.path.join(ROOT, image)
    qrun.start()
    seen = ''
    if confirm:
        # QEMU takes ~60 s to reach the chooser.  Poll for it instead of
        # sleeping a fixed amount: an early ENTER is eaten by the splash.
        for _ in range(100):
            seen = qrun.read_screen()
            if 'Boot Menu' in seen or 'Booting CatOS from disk' in seen:
                qrun.type_cmd('')
                break
            time.sleep(1)
        return qrun.wait_prompt(40), seen
    return qrun.wait_prompt(100), ''


def mode_lines():
    """`dmesg` prints klog to the VGA screen (not the serial log), and
    contains() only checks the last 200 chars, so take the whole screen and
    keep just the BOOT: lines."""
    qrun.type_cmd('dmesg')
    time.sleep(2)
    scr = qrun.read_screen()
    return [l for l in scr.splitlines() if 'BOOT:' in l]


def main():
    r = Results('phase18')

    # --- developer ISO: must land straight in a shell ---
    ok, _ = boot('dev.iso')
    r.check('dev.iso reaches a prompt', ok)
    if ok:
        scr = qrun.read_screen()
        r.check('dev.iso skips setup', 'CatOS Setup' not in scr, scr[-220:])
        # CD boot now uses the live RAM disk as the root volume (hd1p1 when
        # a hard disk is attached), never the installed system on hd0p1.
        r.check('dev.iso lands in the live RAM disk shell',
                'hd1p1:' in scr and 'live RAM disk' in scr, scr[-220:])
        lines = mode_lines()
        r.check('dev ISO passes catos_mode=live',
                any('BOOT: live' in l for l in lines), str(lines[-4:]))

    # --- release ISO: auto -> installed system chooser ---
    ok2, menu = boot('catos.iso', confirm=True)
    r.check('release ISO reaches a prompt', ok2)
    if ok2:
        r.check('release ISO does not force setup',
                'No installed CatOS was found' not in menu, menu[-250:])
        r.contains(menu, 'Boot Menu', 'installed volume shows the chooser')
        lines = mode_lines()
        r.check('release ISO passes catos_mode=auto',
                any('BOOT: auto' in l for l in lines), str(lines[-4:]))

    with open(qrun.SERIAL, errors='replace') as f:
        log = f.read()
    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    os.environ.pop('QRUN_IMAGE', None)
    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
