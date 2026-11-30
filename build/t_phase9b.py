#!/usr/bin/env python3
"""t_phase9b.py - Phase 9b acceptance: complete driver model for programs.

  1. A .ce can enumerate the driver table (drv_list) and read back its own
     registration (drv_info), not just register blindly.
  2. `drvinstall` records the driver in /etc/drivers.conf.
  3. That entry is loaded automatically on the next boot.
  4. `drvuninstall` removes it and the next boot no longer loads it.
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
    r = Results('phase9b')
    if not fresh_boot():
        r.check('boot', False)
        r.report(); qrun.stop(); return 1

    # a previous run may have left an entry behind; start from a clean slate
    cmd('drvuninstall cmos-rtc', 2.0)
    cmd('drvunload cmos-rtc', 2.0)

    # the full CE-side API
    scr = cmd('drvload /bin/cmosdrv.ce', 8.0)
    r.contains(scr, 'driver table has', 'drv_list enumerates the table from a .ce')
    r.contains(scr, 'verified: kind=4', 'drv_info reads the registration back')
    r.contains(scr, 'CMOS seconds BCD =', 'port access still works')

    # install for boot
    scr = cmd('drvinstall /bin/cmosdrv.ce', 10.0)
    r.contains(scr, "will load at every boot", 'drvinstall records the driver')
    scr = cmd('drvconf', 2.0)
    r.contains(scr, '/bin/cmosdrv.ce', 'drvconf lists the installed path')
    r.contains(scr, 'cmos-rtc', 'drvconf records the driver name')

    # it must come back after a reboot
    if not fresh_boot():
        r.check('reboot', False)
        r.report(); qrun.stop(); return 1
    scr = cmd('drivers', 2.0)
    r.contains(scr, 'cmos-rtc', 'the installed driver is loaded at boot')

    # uninstall stops it
    scr = cmd('drvuninstall cmos-rtc', 2.0)
    r.contains(scr, 'removed', 'drvuninstall removes the boot entry')
    scr = cmd('drvconf', 2.0)
    r.check('conf empty', 'no such' not in scr and '/bin/cmosdrv.ce' not in scr,
            scr[-200:])

    if not fresh_boot():
        r.check('reboot 2', False)
        r.report(); qrun.stop(); return 1
    scr = cmd('drivers', 2.0)
    r.check('not autoloaded', 'cmos-rtc' not in scr, scr[-200:])

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
