#!/usr/bin/env python3
"""t_phase18d.py - Phase 18d acceptance: multi-disk detection.

The ATA PIO driver used to stop at the first drive that answered IDENTIFY,
so a second disk was invisible to the whole storage stack and the boot menu
could only ever list one CatOS.  This checks both layers:

  1. `disk` reports two disks
  2. the boot menu lists a CatOS entry for each of them
"""
import os
import shutil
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
D1 = os.path.join(HERE, 'blank.img')
D2 = os.path.join(HERE, 'disk2.img')


def ensure_disks():
    """Two identical CatOS volumes: copy the one the installer test produced."""
    if not os.path.exists(D1):
        raise SystemExit('run t_phase18b.py first: %s missing' % D1)
    if not os.path.exists(D2):
        shutil.copyfile(D1, D2)


def start():
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    os.environ['QRUN_IMAGE'] = os.path.join(ROOT, 'catos.iso')
    os.environ['QRUN_DRIVE'] = (
        '-drive file=%s,format=raw,if=ide,index=0 '
        '-drive file=%s,format=raw,if=ide,index=1' % (D1, D2))
    qrun.start()


def main():
    r = Results('phase18d')
    ensure_disks()
    start()

    menu = ''
    for _ in range(130):
        menu = qrun.read_screen()
        if 'Boot Menu' in menu and 'CatOS Setup' in menu:
            break
        time.sleep(1)

    r.contains(menu, 'hd0p', 'menu lists the CatOS on disk 0')
    r.contains(menu, 'hd1p', 'menu lists the CatOS on disk 1')

    # Both volumes must be visible to the block layer too.
    qrun.mon(['sendkey esc'], 0.4)
    time.sleep(3)
    qrun.type_cmd('disk')
    time.sleep(2.5)
    scr = qrun.read_screen()
    r.contains(scr, 'disks         : 2', 'block layer reports two disks')
    r.contains(scr, '/dev/hd1', 'the second disk is enumerated')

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
