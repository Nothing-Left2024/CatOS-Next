#!/usr/bin/env python3
"""t_phase3b2.py - Phase 3b-2 acceptance: copy-on-write fork.

  * forktest still proves write isolation (parent 100 / child 777).
  * Repeating fork does not exhaust memory: with COW the child shares the
    parent's pages until one side writes, so N forks cost far less than N
    full address-space copies (the old behaviour).
"""
import os
import re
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


def free_pages(scr):
    """Pull the free-frame count from `mem` (`free   : N MiB  (M pages)`)."""
    m = re.findall(r'free\s*:[^\n]*\((\d+)\s*pages\)', scr, re.I)
    if not m:
        return None
    try:
        return int(m[-1])
    except ValueError:
        return None


def main():
    r = Results('phase3b2')
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    qrun.start()
    if not qrun.wait_prompt(90):
        r.check('iso boots', False)
        r.report(); qrun.stop(); return 1

    scr = cmd('mem', 1.5)
    before = free_pages(scr)
    r.check('mem reports free pages', before is not None, scr[-200:])

    scr = cmd('run /bin/forktest.ce', 6.0)
    r.contains(scr, '[fork] PASS isolation', 'COW fork keeps write isolation')
    r.contains(scr, '[exit code: 0]', 'forktest exits cleanly under COW')

    scr = cmd('mem', 1.5)
    after = free_pages(scr)
    if before is not None and after is not None:
        # A deep copy of the ~4 MiB window costs up to 1024 pages; COW only
        # copies the handful of pages either side actually writes.
        used = before - after
        r.check('fork did not copy the whole address space (used=%d pages)' % used,
                0 <= used < 200, 'before=%s after=%s' % (before, after))
    else:
        r.check('mem readable after fork', False, scr[-200:])

    # three more forks in a row must stay healthy (no page leak / UAF)
    ok = True
    for i in range(3):
        scr = cmd('run /bin/forktest.ce', 6.0)
        if '[fork] PASS isolation' not in scr:
            ok = False
            break
    r.check('repeated forks stay healthy', ok, scr[-200:])

    scr = cmd('mem', 1.5)
    final = free_pages(scr)
    if after is not None and final is not None:
        r.check('no page leak across repeated forks',
                after - final < 400, 'after=%s final=%s' % (after, final))

    log = open(qrun.SERIAL, errors='replace').read()
    r.check('no faults', not any(x in log for x in ('[exc]', '[kill]', 'triple fault')),
            log[-300:])

    qrun.stop()
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
