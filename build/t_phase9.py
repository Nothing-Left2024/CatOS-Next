#!/usr/bin/env python3
"""t_phase9.py - driver model: builtin table, user-installed driver, boot origin.

  1. `drivers` lists the compiled-in drivers (ata-pio, ahci, pcnet, ...).
  2. `drvload /bin/cmosdrv.ce` lets a normal ring-3 program claim a name and
     an IO port range, use it, and get refused outside that range.
  3. The installed driver shows up in `drivers` and can be removed with
     `drvunload`.
  4. `version` reports where the kernel came from (GRUB/CD-ROM on the ISO).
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


def drivers_table(scr):
    """Only the last `drivers` table, so echoed command lines do not count."""
    marker = 'name          kind'
    i = scr.rfind(marker)
    return scr[i:] if i >= 0 else ''


def cmd(line, wait=1.5):
    qrun.type_cmd(line)
    time.sleep(wait)
    return qrun.read_screen()


def main():
    r = Results('phase9')
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    if not qrun.wait_prompt(90):
        r.check('iso boots', False)
        r.report(); qrun.stop(); return 1

    scr = cmd('drivers', 2.0)
    for name in ('ata-pio', 'ahci', 'pcnet', 'vga-text', 'ps2-kbd'):
        r.contains(scr, name, 'builtin driver %s is listed' % name)
    r.contains(scr, 'builtin', 'builtin drivers are marked as such')

    scr = cmd('drvload /bin/cmosdrv.ce', 6.0)
    r.contains(scr, '[cmos-rtc] registered', 'user driver registered from ring 3')
    r.contains(scr, 'ports 0x70..0x71', 'the granted port range is reported')
    r.contains(scr, 'CMOS seconds BCD =', 'the driver read a real port')
    r.contains(scr, 'correctly denied', 'ports outside the grant are refused')
    r.check('no grant leak', 'LEAK' not in scr, scr[-200:])
    r.contains(scr, 'drvload: installed', 'drvload reports the installation')

    scr = cmd('drivers', 2.0)
    tbl = drivers_table(scr)
    r.contains(tbl, 'cmos-rtc', 'installed driver appears in the table')
    r.contains(tbl, 'orphan', 'its process is gone, so the grant is revoked')

    scr = cmd('drvunload cmos-rtc', 2.0)
    r.contains(scr, 'removed cmos-rtc', 'drvunload removes a user driver')
    scr = cmd('drivers', 2.0)
    tbl = drivers_table(scr)
    r.check('driver gone', tbl and 'cmos-rtc' not in tbl, tbl[-200:] or scr[-200:])

    scr = cmd('version', 2.0)
    r.contains(scr, 'boot:', 'version reports the boot origin')
    r.contains(scr, 'GRUB', 'the ISO path is identified as GRUB')

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
