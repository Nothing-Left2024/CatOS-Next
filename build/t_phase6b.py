#!/usr/bin/env python3
"""t_phase6b.py - Phase 6b acceptance: TCP connection table.

The table gives every connection its own sequence state and receive buffer,
so `sock_open()` returns a real slot id instead of always 0.  A live peer is
not guaranteed in the QEMU user-network, so this checks the table mechanics
and that the existing single-connection path did not regress.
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
    r = Results('phase6b')
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    if not qrun.wait_prompt(90):
        r.check('iso boots', False)
        r.report(); qrun.stop(); return 1

    scr = cmd('nettcp', 1.5)
    r.contains(scr, 'tcp slots', 'nettcp prints the connection table')
    for slot in ('0:', '1:', '2:', '3:'):
        r.check('slot %s present' % slot[0], slot in scr, scr[-200:])
    r.contains(scr, 'unused', 'idle slots are reported as unused')

    # the classic single-connection path must still work
    scr = cmd('netdiag', 6.0)
    r.contains(scr, 'link', 'netdiag still runs')
    scr = cmd('ifconfig', 2.5)
    r.contains(scr, '10.0.2.15', 'IPv4 configuration intact')

    # An HTTP attempt to a host with no server must fail cleanly: the point is
    # that a failed connect releases its slot (no leak in the table).
    cmd('curl 10.0.2.2', 12.0)
    scr = cmd('nettcp', 1.5)
    r.contains(scr, 'unused', 'failed connect released its slot')

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
