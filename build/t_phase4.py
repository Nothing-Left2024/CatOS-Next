#!/usr/bin/env python3
"""t_phase4.py - Phase 4 acceptance: uid model, privilege checks, audit ring.

  * boot as root, whoami -> root
  * login user -> whoami shows user
  * format / install / kill as user -> permission denied
  * cat /etc/shadow as user -> permission denied
  * audit shows the denials
  * login root root -> elevated again; format gate no longer denies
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


def cmd(qrun, line, wait=0.9):
    qrun.type_cmd(line)
    time.sleep(wait)
    return qrun.read_screen()


def main():
    r = Results('phase4')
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

    scr = cmd(qrun, 'whoami', 0.8)
    r.contains(scr, 'root (uid 0', 'boot identity is root')

    scr = cmd(qrun, 'login user', 0.9)
    r.contains(scr, 'logged in as user', 'login user succeeds')
    scr = cmd(qrun, 'whoami', 0.8)
    r.contains(scr, 'user (uid 1', 'whoami reflects new uid')

    scr = cmd(qrun, 'format', 0.9)
    r.contains(scr, 'permission denied', 'format gated for non-root')
    scr = cmd(qrun, 'install', 0.9)
    r.contains(scr, 'permission denied', 'install gated for non-root')
    scr = cmd(qrun, 'cat /etc/shadow', 0.9)
    r.contains(scr, 'permission denied', 'protected file denied for non-root')
    scr = cmd(qrun, 'kill 1', 0.9)
    r.contains(scr, 'permission denied', 'kill gated for non-root')

    scr = cmd(qrun, 'audit', 1.0)
    r.contains(scr, 'deny cat', 'audit recorded denied cat')
    r.contains(scr, 'deny cmd', 'audit recorded denied command')
    r.contains(scr, 'user', 'audit shows the acting uid')

    scr = cmd(qrun, 'login root root', 0.9)
    r.contains(scr, 'logged in as root', 'root login with password')
    scr = cmd(qrun, 'whoami', 0.8)
    r.contains(scr, 'root (uid 0', 'elevated back to root')

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', '[kill]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
