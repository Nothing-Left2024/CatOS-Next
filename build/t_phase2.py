#!/usr/bin/env python3
"""t_phase2.py - kernel-side acceptance for Phase 2 (fd / pipe / signal).

Also re-runs synctest to prove Phase 1 did not regress under the multi-open
file pool.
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


def serial_text():
    try:
        with open(qrun.SERIAL, 'r', errors='replace') as fh:
            return fh.read()
    except OSError:
        return ''


def main():
    r = Results('phase2')
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    if not qrun.wait_prompt(75):
        r.check('iso boots', False)
        r.report()
        qrun.stop()
        return 1

    qrun.type_cmd('iptest')
    time.sleep(6)

    log = serial_text()
    scr = qrun.read_screen()
    r.check('iptest started', '[ipc] selftest begin' in log, log[-200:])
    for name, key in [
        ('stdio fd 0/1/2', 'stdio fd 0/1/2'),
        ('pipe create', 'pipe create'),
        ('pipe round-trip', 'pipe round-trip'),
        ('dup2 stdio', 'dup2 stdio'),
        ('multi-open isolation', 'multi-open isolation'),
        ('two handles readable', 'two handles readable'),
        ('signal handler delivery', 'signal handler delivery'),
    ]:
        r.check(name, ('[ipc] PASS ' + key) in log, log[-300:])
    r.check('iptest all pass',
            '[ipc] ALL PASS' in log or 'iptest: PASS' in scr,
            scr[-160:])

    # Phase 1 regression: synctest must still pass after the fs pool change
    qrun.type_cmd('synctest')
    time.sleep(25)
    scr2 = qrun.read_screen()
    r.check('Phase 1 synctest no regression',
            'synctest: PASS' in scr2, scr2[-200:])

    r.check('no faults',
            not any(x in log for x in ('[exc]', '[kill]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
