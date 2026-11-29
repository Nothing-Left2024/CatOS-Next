#!/usr/bin/env python3
"""t_phase5d.py - Phase 5d acceptance: metadata journal + rollback.

  1. `journal` reports an active journal with 22 slots.
  2. Normal FAT work still succeeds (touch/cp/mv/rm) with the journal on.
  3. `jtest` stages an UNCOMMITTED FAT change and hard-resets the machine.
     After the reboot the journal must report a rollback and `fsck` must be
     clean -- i.e. the on-disk FAT never kept the uncommitted write.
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


def cmd(line, wait=1.5):
    qrun.type_cmd(line)
    time.sleep(wait)
    return qrun.read_screen()


def fresh_boot():
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    return qrun.wait_prompt(90)


def main():
    r = Results('phase5d')
    # Journal rollback can only be observed if the journal record actually
    # reaches the disk before the "power cut".  The default vhdx backend
    # buffers writes, so use writethrough for this scenario.
    os.environ['QRUN_DRIVE'] = ('-drive file=' +
                                os.path.join(ROOT, 'disk.vhdx') +
                                ',format=vhdx,if=ide,cache=writethrough')

    # ---- boot 1: journal attached, normal IO works ---------------------
    if not fresh_boot():
        r.check('boot #1', False)
        r.report(); qrun.stop(); return 1

    # clear any leak left by earlier experiments before measuring
    cmd('fsck -r', 12.0)

    scr = cmd('journal', 1.5)
    r.contains(scr, 'journal: active', 'journal is active on the volume')
    r.contains(scr, 'slots=22', 'journal exposes 22 slots')

    cmd('touch /j1.txt', 1.8)
    cmd('cp /j1.txt /j2.txt', 2.0)
    cmd('mv /j2.txt /j3.txt', 2.0)
    scr = cmd('ls', 1.8)
    r.contains(scr, 'j3.txt', 'journaled FAT operations still work')
    cmd('rm /j1.txt', 1.8)
    cmd('rm /j3.txt', 1.8)
    scr = cmd('fsck', 8.0)
    r.contains(scr, 'fsck: clean', 'volume clean after journaled operations')

    # ---- controlled crash: uncommitted transaction + hard reset --------
    qrun.type_cmd('jtest')
    time.sleep(2.5)
    # Stop QEMU through the monitor so the disk backend is flushed with the
    # header still ACTIVE; a hard kill would drop the write cache and the
    # rollback would have nothing to replay.
    try:
        qrun.mon(['quit'], 0.4)
    except OSError:
        pass
    time.sleep(2.0)
    qrun.stop()

    # ---- boot 2: the journal must have rolled the sector back ----------
    if not fresh_boot():
        r.check('boot #2', False)
        r.report(); qrun.stop(); return 1

    scr = cmd('journal', 1.5)
    r.contains(scr, 'journal: active', 'journal re-attaches after the crash')
    scr = cmd('fsck', 9.0)
    r.contains(scr, 'fsck: clean', 'no leaked cluster after rollback')

    # The rollback notice goes to the VGA console (and the kernel ring), not
    # to COM1, so read it back through dmesg.
    scr = cmd('dmesg', 2.0)
    r.contains(scr, 'JOURNAL', 'rollback recorded in the kernel log')
    r.contains(scr, 'rolled back', 'rollback message present')

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no kernel panic after the crash', '[BSOD]' not in log, log[-200:])

    qrun.stop()
    os.environ.pop('QRUN_DRIVE', None)
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
