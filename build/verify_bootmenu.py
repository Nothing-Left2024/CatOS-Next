#!/usr/bin/env python3
"""verify_bootmenu.py - boot the RELEASE iso (catos_mode=auto), confirm the
classic boot chooser appears, press ENTER, then confirm normal boot into the
shell using the boot-medium root (CD -> RAM disk live)."""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
os.environ['QRUN_ISO'] = '1'
os.environ['QRUN_IMAGE'] = os.path.join(ROOT, 'catos.iso')
import qrun  # noqa: E402


def main():
    qrun.stop()
    try:
        os.remove(qrun.SERIAL)
    except OSError:
        pass
    t0 = time.time()
    qrun.start()
    seen = ''
    for _ in range(120):
        seen = qrun.read_screen()
        if 'Boot Menu' in seen or 'Booting CatOS from disk' in seen:
            break
        time.sleep(1)
    print('menu_seen=%s in %.1fs' % ('Boot Menu' in seen, time.time() - t0),
          flush=True)
    print('===== menu screen =====')
    print(seen)
    print('===== sending ENTER =====', flush=True)
    qrun.type_cmd('')                      # bare ENTER picks highlighted entry
    ok = qrun.wait_prompt(60)
    print('prompt_after_enter=%s' % ok, flush=True)
    print('===== final screen =====')
    print(qrun.read_screen())
    qrun.stop()
    return 0 if ('Boot Menu' in seen and ok) else 1


if __name__ == '__main__':
    sys.exit(main())
