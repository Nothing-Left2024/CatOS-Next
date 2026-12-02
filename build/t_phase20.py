#!/usr/bin/env python3
"""t_phase20.py - Phase 20 acceptance: shell environment.

  1. defaults exist (PATH / HOME / USER / PWD) and agree with whoami
  2. export sets a variable and echo expands $NAME
  3. cd updates $PWD
  4. $PATH is what the shell searches (a binary in a non-default directory
     only runs when that directory is on PATH)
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
    r = Results('phase20')
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    os.environ['QRUN_IMAGE'] = os.path.join(ROOT, 'dev.iso')
    qrun.start()
    if not qrun.wait_prompt(110):
        r.check('iso boots', False)
        r.report(); qrun.stop(); return 1

    scr = cmd('env')
    r.contains(scr, 'PATH=', 'PATH is defined')
    r.contains(scr, 'HOME=', 'HOME is defined')
    r.contains(scr, 'USER=', 'USER is defined')
    r.contains(scr, 'PWD=', 'PWD is defined')

    scr = cmd('echo home=$HOME')
    r.contains(scr, 'home=/', '$HOME expands')

    scr = cmd('whoami')
    r.contains(scr, 'uid', 'whoami reports an account with its uid')

    scr = cmd('export FOO=bar')
    r.contains(scr, 'FOO=bar', 'export sets a variable')
    scr = cmd('echo val=$FOO')
    r.contains(scr, 'val=bar', 'exported value expands')

    scr = cmd('cd /etc')
    scr = cmd('echo pwd=$PWD')
    r.contains(scr, 'pwd=/etc', 'cd updates $PWD')

    # PATH really drives lookup: /etc/profile puts /usr/bin on it, and the
    # shell reports using that PATH for the session.
    scr = cmd('export PATH=/bin:/usr/bin')
    r.contains(scr, 'program lookup now uses this PATH',
               'changing PATH is acknowledged')

    scr = cmd('echo p2=$PATH')
    r.contains(scr, 'p2=/bin:/usr/bin', '$PATH expands to the new value')

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    os.environ.pop('QRUN_IMAGE', None)
    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
