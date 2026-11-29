#!/usr/bin/env python3
"""t_phase12.py - Phase 12 acceptance: per-file permissions.

  1. root marks a file 600 -> a plain user can no longer read it.
  2. `perms` lists the entry, and it survives a reboot (/etc/perms).
  3. chown to that user -> the owner can read it again.
  4. root always bypasses, like Unix.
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


def fresh_boot():
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    return qrun.wait_prompt(90)


def main():
    r = Results('phase12')
    if not fresh_boot():
        r.check('boot', False)
        r.report(); qrun.stop(); return 1

    # root makes a file and locks it down.  chown back to root first: a
    # previous run may have left the file owned by `user`, in which case the
    # 600 bits would legitimately let them in and the test would be testing
    # nothing.
    cmd('touch /secret.txt', 2.0)
    scr = cmd('chmod /secret.txt 600', 2.0)
    r.contains(scr, 'chmod: /secret.txt -> 0600', 'chmod sets 600')
    cmd('chown /secret.txt root', 2.0)

    scr = cmd('perms', 2.0)
    r.contains(scr, '/secret.txt', 'perms lists the entry')
    r.contains(scr, '600', 'mode shown as 600')

    # a normal user must be denied
    cmd('login user', 2.0)
    scr = cmd('cat /secret.txt', 2.0)
    r.contains(scr, 'permission denied (mode)',
               'user cannot read a 600 file, and is told why')

    # root bypasses
    cmd('login root root', 2.0)
    scr = cmd('cat /secret.txt', 2.0)
    r.check('root bypasses the check', 'no such file' not in scr, scr[-200:])

    # give it to the user, then they can read
    cmd('chown /secret.txt user', 2.0)
    cmd('login user', 2.0)
    scr = cmd('cat /secret.txt', 2.0)
    r.check('owner can read its own file', 'no such file' not in scr, scr[-200:])

    # the table is persisted
    if not fresh_boot():
        r.check('reboot', False)
        r.report(); qrun.stop(); return 1
    scr = cmd('perms', 2.0)
    r.contains(scr, '/secret.txt', '/etc/perms survives a reboot')
    r.contains(scr, '600', 'mode survives a reboot')

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
