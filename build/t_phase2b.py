#!/usr/bin/env python3
"""t_phase2b.py - CE ABI 2.16 acceptance from ring 3.

Runs iptest_ce.ce (built against the appended fd/pipe/signal slots) plus the
older builtins, to prove the appended ABI did not shift existing slot indices.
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
    r = Results('phase2b')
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

    qrun.type_cmd('run /bin/iptest_ce.ce')
    time.sleep(4)
    scr = qrun.read_screen()
    for name, key in [
        ('CE pipe round-trip', 'PASS pipe round-trip'),
        ('CE fd read', 'PASS fd read'),
        ('CE dup2 write', 'PASS dup2 write'),
        ('CE all pass', '[iptest.ce] ALL PASS'),
        ('CE exit code 0', '[exit code: 0]'),
    ]:
        r.contains(scr, key, name)

    # old ABI slots still work after the append
    qrun.type_cmd('run /bin/add.ce 30 12')
    time.sleep(2)
    scr = qrun.read_screen()
    r.contains(scr, '[exit code: 42]', 'old ABI slot indices unchanged')

    log = serial_text()
    r.check('no faults', not any(x in log for x in ('[exc]', '[kill]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
