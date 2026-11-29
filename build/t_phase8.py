#!/usr/bin/env python3
"""t_phase8.py - boot splash, installed-system detection, CDE close fix.

  1. splash: the startup screen shows the logo and a progress bar that
     reaches 100% before the shell banner.
  2. installed disk: boot reports the installed version and compares it with
     the running medium.
  3. diskless (live): boot says nothing is installed.
  4. cdeclose.ce: closing a hosted program's window must NOT deliver
     CDE_EVT_QUIT to the host (that used to make the desktop exit and leave
     the system looking frozen).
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


def main():
    r = Results('phase8')

    # ---- installed disk -------------------------------------------------
    if not fresh_boot():
        r.check('installed boot', False)
        r.report(); qrun.stop(); return 1

    scr = qrun.read_screen()
    r.contains(scr, 'system: installed', 'sysmode still detects an installed system')

    # The boot lines scroll away behind the banner: read them back via dmesg
    # and the `version` command instead of the visible console.
    scr = cmd('dmesg', 1.8)
    r.contains(scr, 'using installed system', 'boot selected the installed volume')
    scr = cmd('version', 1.8)
    r.contains(scr, 'CatOS 0.20', 'version reports the kernel version')
    r.contains(scr, 'volume /etc/version', 'version inspects the installed volume')

    # splash must have drawn its logo and completed before the banner
    log = open(qrun.SERIAL, errors='replace').read()
    r.contains(log, '[sh] clear', 'shell reached its clear step (splash finished)')

    # ---- the CDE close regression --------------------------------------
    scr = cmd('run /bin/cdeclose.ce', 24)
    r.contains(scr, '[cdeclose] PASS', 'closing the host window no longer kills the host')
    r.contains(scr, '[exit code: 0]', 'cdeclose exits cleanly')

    scr = cmd('echo alive-after-cde', 2.0)
    r.contains(scr, 'alive-after-cde', 'shell is still responsive afterwards')

    # ---- diskless / live ------------------------------------------------
    if not fresh_boot(no_disk=True):
        r.check('live boot', False)
        r.report(); qrun.stop(); return 1
    scr = qrun.read_screen()
    r.contains(scr, 'system: live-cd', 'diskless boot is live mode')
    scr = cmd('dmesg', 1.8)
    r.contains(scr, 'no installed system found', 'boot says nothing is installed')

    qrun.stop()
    os.environ.pop('QRUN_NO_DISK', None)
    r.report()
    return r.exit_code()


if __name__ == '__main__':
    sys.exit(main())
