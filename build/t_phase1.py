#!/usr/bin/env python3
"""t_phase1.py - kernel-side acceptance for Phase 1 (sync + kthreads).

Boots the ISO, runs `synctest`, and asserts on the COM1 trace:
  * two kernel threads + spinlock: 200000 increments, exact
  * two kernel threads + mutex:    400 increments with real contention
  * lockdep wait-for-graph checker exercised
  * no faults / no unexpected [kill]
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
    r = Results('phase1')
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

    qrun.type_cmd('synctest')
    time.sleep(25)  # spin 200k + mutex contention + lockdep

    log = serial_text()
    r.check('selftest started', '[sync] selftest begin' in log, log[-200:])
    r.check('spinlock 200k exact', '[sync] PASS spinlock 200k increments' in log,
            log[-400:])
    r.check('mutex contention exact', '[sync] PASS mutex 400 increments' in log,
            log[-400:])
    r.check('lockdep AB-BA detected', '[sync] PASS lockdetects AB-BA' in log,
            log[-400:])
    # COM1 writes are buffered per test; the final verdict also lands on
    # VGA and the shell prints `synctest: PASS`.  Accept either source.
    scr_early = qrun.read_screen()
    r.check('selftest all pass',
            '[sync] ALL PASS' in log or 'synctest: PASS' in scr_early,
            ('log=%r screen=%r' % (log[-80:], scr_early[-80:])))
    r.check('no faults', not any(x in log for x in ('[exc]', '[kill]', 'triple fault')),
            log[-400:])

    scr = qrun.read_screen()
    r.check('shell alive after selftest', '$ ' in scr or scr.rstrip().endswith('$'),
            scr[-160:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
