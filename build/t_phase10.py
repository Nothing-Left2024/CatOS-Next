#!/usr/bin/env python3
"""t_phase10.py - Phase 10 acceptance: user threads.

  * four threads run in one address space and write shared globals
  * each gets a distinct stack
  * thread_join returns after they finish, and the process survives
  * `threads` reports live thread counts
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
    r = Results('phase10')
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    if not qrun.wait_prompt(90):
        r.check('iso boots', False)
        r.report(); qrun.stop(); return 1

    scr = cmd('run /bin/threadtest.ce', 12)
    r.contains(scr, '[thread] created 4 threads', 'four threads were created')
    r.contains(scr, '[thread] PASS', 'shared globals + separate stacks verified')
    r.contains(scr, 'separate stacks', 'stack isolation reported')
    r.contains(scr, '[exit code: 0]', 'process exits cleanly after joins')
    r.check('no thread failures', 'FAIL' not in scr, scr[-200:])

    scr = cmd('echo alive-after-threads', 2.0)
    r.contains(scr, 'alive-after-threads', 'shell works after the thread test')

    scr = cmd('threads', 1.8)
    r.contains(scr, 'threads', 'threads command runs')
    r.check('no leaked threads', 'no user threads' in scr or
            not any(x in scr for x in ('4', '3', '2', '1')),
            scr[-200:])

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
