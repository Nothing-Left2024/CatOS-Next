#!/usr/bin/env python3
"""t_phase6_users.py - persistent accounts, per-user home, live/installed gating.

Scenario 1 (disk attached = installed):
  users -> useradd -> login (lands in /home/<name>) -> write a file ->
  reboot -> account and file survive -> userdel keeps the home.

Scenario 2 (QRUN_NO_DISK = live CD / RAM disk):
  `system: live-cd` and useradd is refused with an install hint.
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


def users_table(scr):
    """Return the text after the final `users` header row, so assertions do
    not trip over the typed command (`useradd bob pw` echoes `bob`)."""
    marker = 'user        uid  home'
    i = scr.rfind(marker)
    return scr[i:] if i >= 0 else ''


def cmd(line, wait=1.2):
    qrun.type_cmd(line)
    time.sleep(wait)
    return qrun.read_screen()


def fresh_boot(no_disk=False):
    qrun.stop()
    if no_disk:
        os.environ['QRUN_NO_DISK'] = '1'
    else:
        os.environ.pop('QRUN_NO_DISK', None)
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    return qrun.wait_prompt(90)


def scenario_installed(r):
    if not fresh_boot():
        r.check('installed boot', False)
        return

    scr = qrun.read_screen()
    r.contains(scr, 'system: installed', 'boot reports installed mode')

    scr = cmd('users', 1.5)
    r.contains(scr, 'root', 'users lists root')
    r.contains(scr, '/home/user', 'users lists the built-in user home')

    cmd('userdel alice', 1.8)       # idempotent: a previous run may have left her
    scr = cmd('useradd alice pw123', 2.2)
    r.contains(scr, 'created alice', 'useradd creates an account')
    scr = cmd('users', 1.5)
    r.contains(scr, 'alice', 'useradd persisted to the table')
    r.contains(scr, '/home/alice', 'useradd created the home path')

    scr = cmd('login alice pw123', 2.0)
    r.contains(scr, 'logged in as alice', 'login with the new password')
    scr = cmd('whoami', 1.2)
    r.contains(scr, 'alice (uid 2', 'whoami shows the new uid')
    r.contains(scr, '/home/alice', 'whoami shows the home')

    scr = cmd('pwd', 1.2)
    r.contains(scr, '/home/alice', 'login lands in the user home (local storage)')

    scr = cmd('touch mine.txt', 1.8)
    scr = cmd('ls', 1.5)
    r.contains(scr, 'mine.txt', 'user can write in its own storage')

    scr = cmd('login root root', 2.0)
    r.contains(scr, 'logged in as root', 'root can log back in')

    # ---- reboot: the account and its file must survive ------------------
    if not fresh_boot():
        r.check('installed reboot', False)
        return
    scr = cmd('users', 1.8)
    r.contains(scr, 'alice', 'account survives a reboot (/etc/passwd)')
    scr = cmd('cat /home/alice/mine.txt', 2.0)
    r.check('user file survives reboot',
            'no such file' not in scr and 'mine.txt' in scr, scr[-200:])

    scr = cmd('userdel alice', 2.0)
    r.contains(scr, 'removed alice', 'userdel removes the account')
    scr = cmd('users', 1.5)
    tbl = users_table(scr)
    r.check('account gone from table', tbl and 'alice' not in tbl, tbl[-200:] or scr[-160:])
    scr = cmd('ls /home', 1.5)
    r.contains(scr, 'alice', 'userdel keeps the home directory')


def scenario_live(r):
    if not fresh_boot(no_disk=True):
        r.check('live boot', False)
        return
    scr = qrun.read_screen()
    r.contains(scr, 'system: live-cd', 'diskless boot reports live mode')

    scr = cmd('useradd bob pw', 2.5)
    r.contains(scr, 'needs durable storage', 'live mode refuses persistent accounts')
    scr = cmd('users', 2.0)
    tbl = users_table(scr)
    r.check('live mode has no bob', tbl and 'bob' not in tbl, tbl[-160:] or scr[-160:])


def main():
    r = Results('phase6-users')
    scenario_installed(r)
    scenario_live(r)
    qrun.stop()
    os.environ.pop('QRUN_NO_DISK', None)
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
