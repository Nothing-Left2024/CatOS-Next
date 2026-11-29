#!/usr/bin/env python3
"""t_phase15.py - Phase 15 acceptance: TCP retransmission timer.

The QEMU user-network gives no way to drop packets, and no guaranteed TCP
server, so the timer is verified with an in-kernel self-test that fabricates
an overdue segment: net_tick() must retransmit it once, and retire the
connection after five failed rounds instead of hanging the caller forever.

Also checks the existing network path did not regress.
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
    r = Results('phase15')
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    if not qrun.wait_prompt(90):
        r.check('iso boots', False)
        r.report(); qrun.stop(); return 1

    scr = cmd('netdiag', 5.0)
    r.contains(scr, 'link', 'network comes up as before')

    scr = cmd('rtxtest', 3.0)
    r.contains(scr, 'retransmit ok', 'timer fires once and then retires the link')
    r.check('no timer failure', 'FAIL' not in scr, scr[-200:])

    scr = cmd('nettcp', 1.8)
    r.contains(scr, 'tcp slots', 'connection table still readable')
    r.contains(scr, 'unused', 'the self-test released its slot')

    scr = cmd('ifconfig', 2.0)
    r.contains(scr, '10.0.2.15', 'IPv4 configuration intact')

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
