#!/usr/bin/env python3
"""t_phase3.py - Phase 3a acceptance: stack guard page + wild-pointer isolation.

  * stackguard.ce overflows its stack -> diagnosed STACK OVERFLOW, shell lives
  * crashtest.ce wild pointer -> still a plain PAGE FAULT (not misdiagnosed)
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
    r = Results('phase3')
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

    qrun.type_cmd('run /bin/stackguard.ce')
    time.sleep(4)
    log = serial_text()
    scr = qrun.read_screen()
    r.check('stack overflow diagnosed',
            '[exc] STACK OVERFLOW (guard page)' in log, log[-300:])
    r.contains(scr, 'killed: STACK OVERFLOW', 'VGA shows STACK OVERFLOW')
    r.check('shell survives stack overflow',
            '$ ' in scr or scr.rstrip().endswith('$'), scr[-120:])

    # A wild pointer far above the user window must NOT be called overflow.
    qrun.type_cmd('run /bin/crashtest.ce')
    time.sleep(3)
    log2 = serial_text()
    tail = log2[log2.rfind('[exc] vec=14'):] if '[exc] vec=14' in log2 else ''
    r.check('wild pointer still PAGE FAULT',
            '[kill]' in tail and 'cr2=0x40000000' in tail, tail[:300])
    r.check('wild pointer not misdiagnosed', 'STACK OVERFLOW' not in tail, tail[:300])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
