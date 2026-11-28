#!/usr/bin/env python3
"""t_phase3b.py - Phase 3b acceptance: fork() + address-space isolation.

  * forktest.ce forks; parent and child each write a global; neither sees
    the other's change -> PASS isolation
  * PROC_MAX enlarged to 32, so multiple children can coexist
  * shell survives, no faults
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


def main():
    r = Results('phase3b')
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

    qrun.type_cmd('run /bin/forktest.ce')
    time.sleep(5)
    scr = qrun.read_screen()
    r.contains(scr, '[fork] parent pid=', 'fork returned a child pid to parent')
    r.contains(scr, '[fork] child counter=777', 'child wrote its own copy')
    r.contains(scr, '[fork] PASS isolation', 'parent copy unchanged (write isolation)')
    r.contains(scr, '[exit code: 0]', 'forktest exited cleanly')

    log = open(qrun.SERIAL, errors='replace').read()
    fork_lines = [l for l in log.splitlines() if '[fork]' in l]
    r.check('fork logged in kernel', any('parent=' in l for l in fork_lines),
            str(fork_lines[:3]))
    r.check('no faults', not any(x in log for x in ('[exc]', '[kill]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
