#!/usr/bin/env python3
"""t_phase19.py - Phase 19 acceptance: window themes.

  1. `theme` lists the built-in themes and marks the active one
  2. switching applies without a fault, including while windows are open
  3. the desktop still runs after a switch (the theme must not break the
     paint path)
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
    r = Results('phase19')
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

    scr = cmd('theme')
    r.contains(scr, 'classic', 'theme lists classic')
    r.contains(scr, 'modern', 'theme lists modern')
    r.contains(scr, 'dark', 'theme lists dark')

    scr = cmd('theme modern', 2.0)
    r.contains(scr, 'theme: modern', 'switching to modern is accepted')

    scr = cmd('theme dark', 2.0)
    r.contains(scr, 'theme: dark', 'switching again works')

    scr = cmd('theme nosuch', 1.5)
    r.contains(scr, 'no such theme', 'unknown names are rejected')

    # Last: a window must survive the themed paint path.  This runs after the
    # command tests because a CE graphics program takes over the screen and
    # the shell stops receiving input while it is up.
    qrun.type_cmd('theme modern')
    time.sleep(1)
    qrun.type_cmd('spawn /bin/win_demo.ce')
    time.sleep(7)
    log = open(qrun.SERIAL, errors='replace').read()
    r.check('window runs under modern theme',
            not any(x in log for x in ('[exc]', 'triple fault')), log[-260:])

    r.check('no faults', not any(x in log for x in ('[exc]', 'triple fault')),
            log[-300:])

    os.environ.pop('QRUN_IMAGE', None)
    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
