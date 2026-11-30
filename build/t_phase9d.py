#!/usr/bin/env python3
"""t_phase9d.py - Phase 9d acceptance: resident drivers + interrupt delivery.

  1. `drvload -d` starts a driver as its own background process
  2. it registers a name, publishes /dev/<name> and claims an IRQ
  3. a hardware IRQ reaches it: `irqtest` fires IRQ1, the driver polls it and
     pushes a line into the channel
  4. the shell never blocked -- it kept taking commands the whole time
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


def main():
    r = Results('phase9d')
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    if not qrun.wait_prompt(90):
        r.check('iso boots', False)
        r.report(); qrun.stop(); return 1

    scr = cmd('drvload -d /bin/sensordrv.ce', 2.0)
    r.contains(scr, 'resident driver in background', 'driver started in the background')
    r.check('shell did not block', 'pid' in scr, scr[-160:])

    scr = cmd('drivers', 0.6)
    r.contains(scr, 'sensor', 'the resident driver registered itself')

    scr = cmd('ls /dev', 0.6)
    r.contains(scr, 'sensor', '/dev/sensor exists while it runs')

    # Fire the line three times and read the channel immediately: the demo
    # driver exits after ~5 s, so the whole exchange has to fit before that.
    for _ in range(3):
        cmd('irqtest', 0.3)
    time.sleep(0.3)

    scr = cmd('cat /dev/sensor', 0.8)
    r.contains(scr, 'irq1 fired', 'the claimed IRQ reached the driver')

    scr = cmd('irqstat', 0.8)
    r.contains(scr, 'irq1: owner=', 'the IRQ line shows an owner')

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
