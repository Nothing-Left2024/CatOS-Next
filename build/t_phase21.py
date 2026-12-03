#!/usr/bin/env python3
"""t_phase21.py - Phase 21 acceptance: shell chaining + desktop icons.

  1. $? reports the previous command's exit status
  2. `a && b` runs b only on success, `a || b` only on failure
  3. deskadd / desklist / deskdel manage /etc/desktop.icons
  4. the desktop still starts with a custom icon list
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


def cmd(line, wait=1.6):
    qrun.type_cmd(line)
    time.sleep(wait)
    return qrun.read_screen()


def main():
    r = Results('phase21')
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

    # --- exit status ---
    scr = cmd('run /bin/exitcode.ce 7')
    r.contains(scr, 'exit code: 7', 'a program reports its exit code')
    scr = cmd('echo st=$?')
    r.contains(scr, 'st=7', '$? holds the last exit code')

    # --- chaining ---
    scr = cmd('run /bin/exitcode.ce 0 && echo RAN')
    r.contains(scr, 'RAN', '&& runs the right side on success')
    scr = cmd('run /bin/exitcode.ce 3 && echo SKIPPED')
    r.check('&& skips after failure', 'SKIPPED' not in scr, scr[-200:])
    scr = cmd('run /bin/exitcode.ce 3 || echo RECOVERED')
    r.contains(scr, 'RECOVERED', '|| runs the right side on failure')
    scr = cmd('run /bin/exitcode.ce 0 || echo NOPE')
    r.check('|| skips after success', 'NOPE' not in scr, scr[-200:])

    # --- desktop icon list ---
    scr = cmd('desklist')
    r.check('desklist runs', 'desktop' in scr or 'no desktop icon file' in scr,
            scr[-200:])

    scr = cmd('deskadd Calc /bin/calc.ce 5')
    r.contains(scr, 'desktop icon added', 'deskadd accepts a program')
    scr = cmd('desklist')
    r.contains(scr, 'Calc|/bin/calc.ce', 'the icon is persisted')

    scr = cmd('deskadd Ghost /bin/nope.ce')
    r.contains(scr, 'no such program', 'deskadd rejects a missing program')

    scr = cmd('deskdel Calc')
    r.contains(scr, 'desktop icon removed', 'deskdel removes it')
    # clear first: the screen scrolls, and the older desklist output would
    # still contain the line we are checking for
    cmd('clear', 1.0)
    scr = cmd('desklist')
    r.check('the entry is gone', 'Calc|' not in scr, scr[-200:])

    # --- desktop still comes up with a custom list ---
    cmd('deskadd Calc /bin/calc.ce 5')
    qrun.type_cmd('spawn /bin/desktop.ce')
    time.sleep(8)
    log = open(qrun.SERIAL, errors='replace').read()
    r.check('desktop starts with the custom list',
            not any(x in log for x in ('[exc]', 'triple fault')), log[-260:])

    os.environ.pop('QRUN_IMAGE', None)
    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
