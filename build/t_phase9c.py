#!/usr/bin/env python3
"""t_phase9c.py - Phase 9c acceptance: driver-provided /dev nodes.

A driver that only owns IO ports cannot hand data to programs.  This checks
the data channel:

  1. drv_attach("cmos") publishes /dev/cmos
  2. the node shows up in `ls /dev`
  3. `cat /dev/cmos` reads what the driver pushed
  4. re-running the driver adopts the existing channel instead of failing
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


def main():
    r = Results('phase9c')
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    if not qrun.wait_prompt(90):
        r.check('iso boots', False)
        r.report(); qrun.stop(); return 1

    scr = cmd('drvload /bin/cmosdrv.ce', 9.0)
    r.contains(scr, 'data channel /dev/cmos published',
               'the driver published a data channel')

    scr = cmd('ls /dev', 2.5)
    r.contains(scr, 'cmos', '/dev/cmos appears in the device list')

    scr = cmd('cat /dev/cmos', 2.5)
    r.contains(scr, 'cmos: seconds=', 'cat /dev/cmos returns the pushed data')

    # a second run must adopt the channel, not collide with it
    scr = cmd('drvload /bin/cmosdrv.ce', 9.0)
    r.contains(scr, 'data channel /dev/cmos published',
               'reloading the driver reuses the channel')

    scr = cmd('cat /dev/cmos', 2.5)
    r.contains(scr, 'cmos: seconds=', 'the channel still carries data')

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
