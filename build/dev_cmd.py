#!/usr/bin/env python3
"""dev_cmd.py - boot dev.iso and run shell commands with a long wait window.

Usage:
    python build/dev_cmd.py "run /bin/mmtest.ce" [post_wait]
    python build/dev_cmd.py "smptest;cpu" 8
Commands are separated by ';'.  Prints the VGA screen and serial tail.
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
    line = sys.argv[1] if len(sys.argv) > 1 else ''
    wait = float(sys.argv[2]) if len(sys.argv) > 2 else 3.0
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
    for part in line.split(';'):
        part = part.strip()
        if not part:
            continue
        qrun.type_cmd(part)
        time.sleep(2.0)
    time.sleep(wait)
    print('===== screen =====')
    print(qrun.read_screen())
    print('===== serial (tail) =====')
    try:
        with open(qrun.SERIAL, 'r', errors='replace') as fh:
            print(fh.read()[-3000:])
    except OSError:
        print('no serial')
    return 0


if __name__ == '__main__':
    sys.exit(main())
