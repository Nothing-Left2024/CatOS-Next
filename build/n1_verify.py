#!/usr/bin/env python3
"""n1_verify.py - runtime check for the N1 timer/IOAPIC/DPC upgrade.

Boots dev.iso through El Torito, waits for the shell prompt with a generous
window (the first boot after a rebuild can take >45 s), then runs the
timer/IRQ diagnostic commands and dumps the screen.

Usage:
    python build/n1_verify.py
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

os.environ['QRUN_ISO'] = '1'
import qrun  # noqa: E402


def main():
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    t0 = time.time()
    qrun.start()
    ok = qrun.wait_prompt(150)
    print('boot_prompt=%s in %.1fs' % (ok, time.time() - t0), flush=True)
    if not ok:
        print(qrun.read_screen())
        return 1
    for cmd in ('clock', 'clock -t'):
        qrun.type_cmd(cmd)
        time.sleep(2.0)
    # Nudge the PS/2 mouse so IRQ12 must pass through the IOAPIC and the DPC.
    try:
        print('mouse_move reply: %r' % qrun.mon(['mouse_move 30 10'], 0.1,
                                               capture=True), flush=True)
        for _ in range(12):
            qrun.mon(['mouse_move 30 10'], 0.05)
            qrun.mon(['mouse_move -30 -10'], 0.05)
    except Exception as exc:
        print('mouse injection unavailable: %s' % exc, flush=True)
    qrun.type_cmd('irqstat')
    time.sleep(2.0)
    print('===== screen =====')
    print(qrun.read_screen())
    print('===== serial =====')
    try:
        with open(qrun.SERIAL, 'r', errors='replace') as fh:
            print(fh.read()[-3000:])
    except OSError:
        print('no serial log')
    return 0


if __name__ == '__main__':
    sys.exit(main())
