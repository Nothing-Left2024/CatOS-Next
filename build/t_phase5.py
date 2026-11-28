#!/usr/bin/env python3
"""t_phase5.py - Phase 5a acceptance: persistent kernel log (dmesg).

  1. boot #1: `dmesg` shows this boot's ring; run a command that faults a CE
     (so the log records it); `shutdown` saves /var/log/klog.
  2. boot #2 (same disk): `dmesg -p` shows the previous boot, including the
     fault line; `cat /var/log/klog` proves the file exists on FAT32.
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


def cmd(line, wait=1.0):
    qrun.type_cmd(line)
    time.sleep(wait)
    return qrun.read_screen()


def cmd_expect(line, expect, wait=2.5, tries=3):
    """Retry a shell command: the sendkey transport occasionally drops the
    first character, which turns `ls` into `s` and yields "unknown command".
    Returns the last screen either way."""
    scr = ''
    for _ in range(tries):
        scr = cmd(line, wait)
        if expect in scr:
            return scr
        time.sleep(0.4)
    return scr


def fresh_boot():
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    return qrun.wait_prompt(75)


def main():
    r = Results('phase5')

    # ---- boot 1 ------------------------------------------------------
    if not fresh_boot():
        r.check('boot #1', False)
        r.report(); qrun.stop(); return 1

    scr = cmd('dmesg', 1.5)
    r.contains(scr, 'BOOT', 'dmesg shows the BOOT tag')
    r.contains(scr, 'PROC', 'dmesg shows scheduler init')
    r.contains(scr, 'handing over to shell', 'dmesg reaches shell handoff')

    # Phase 5b: consistency checker.  An old volume may carry clusters that
    # an interrupted write leaked, so repair first and then require clean.
    scr = cmd('fsck', 8.0)
    r.contains(scr, 'files=', 'fsck walked the directory tree')
    scr = cmd('fsck -r', 10.0)
    r.contains(scr, 'repaired=', 'fsck -r reclaims lost clusters')
    scr = cmd('fsck', 8.0)
    r.contains(scr, 'fsck: clean', 'volume consistent after repair')

    # generate a fault so the log has something interesting to persist
    cmd('run /bin/crashtest.ce', 3.0)
    scr = cmd('dmesg', 1.5)
    r.contains(scr, 'FAULT', 'fault recorded in the ring')

    # save: shutdown writes /var/log/klog then powers the machine off, so
    # do NOT try to read the screen afterwards (the monitor port is gone).
    qrun.type_cmd('shutdown')
    time.sleep(4.0)

    # ---- boot 2 ------------------------------------------------------
    if not fresh_boot():
        r.check('boot #2', False)
        r.report(); qrun.stop(); return 1

    scr = cmd('dmesg -p', 2.0)
    r.contains(scr, 'previous boot', 'dmesg -p announces previous boot')
    r.contains(scr, '=== boot', 'saved log carries a boot marker')
    r.contains(scr, 'FAULT', 'previous boot fault survived the reboot')

    # `dmesg -p` already proves the file is readable; list the directory too
    # (a short command: long typed lines occasionally drop their first key).
    scr = cmd_expect('ls /var/log', 'klog', wait=2.0)
    r.contains(scr, 'klog', '/var/log/klog exists on FAT32')

    # boot #2 ended with a clean shutdown, so no crash warning should appear
    r.check('clean shutdown not flagged', 'previous shutdown was UNCLEAN' not in scr,
            scr[-160:])

    # ---- boot 3: simulate a hard power cut ---------------------------
    # Leaving boot #2 by killing QEMU leaves the dirty marker set, which is
    # exactly the state a power cut produces.
    qrun.stop()
    if not fresh_boot():
        r.check('boot #3', False)
        r.report(); qrun.stop(); return 1
    scr3 = qrun.read_screen()
    r.contains(scr3, 'previous shutdown was UNCLEAN',
               'crash detected after a hard power-off')
    r.contains(scr3, 'run fsck -r', 'recovery tells the user to run fsck -r')

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no unexpected kernel panic',
            '[BSOD]' not in log, log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
