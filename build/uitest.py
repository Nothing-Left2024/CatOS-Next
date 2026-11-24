#!/usr/bin/env python3
"""uitest.py - drive the CatOS desktop with a tiny step script and screenshot.

usage:
  python build/uitest.py desktop "move -144 -80; dclick; wait 1; shot fm"

Steps (separated by ';'):
  move DX DY     move the pointer by DX,DY logical pixels
  click          left click
  dclick         left double click
  rclick         right click
  key NAME       send one QEMU key name (ret, esc, up, down, spc, ...)
  type TEXT      type ASCII text
  wait SEC       sleep
  shot NAME      screendump -> build/NAME.png

Everything is logical 320x200: the dump may be 640x400 when QEMU only
offers SVGA, which is exactly 2x.
"""
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import guitest as G


def steps(script):
    for raw in script.split(';'):
        s = raw.strip()
        if not s:
            continue
        head, _, rest = s.partition(' ')
        rest = rest.strip()
        if head == 'move':
            dx, dy = [int(v) for v in rest.split()]
            G.move(dx, dy)
        elif head == 'click':
            G.click('left')
        elif head == 'dclick':
            G.mon(['mouse_button 1'], 0.06)
            G.mon(['mouse_button 0'], 0.06)
            G.mon(['mouse_button 1'], 0.06)
            G.mon(['mouse_button 0'], 0.06)
        elif head == 'rclick':
            G.mon(['mouse_button 2'], 0.08)
            G.mon(['mouse_button 0'], 0.08)
        elif head == 'key':
            G.key(rest)
        elif head == 'type':
            G.type_cmd(rest)
        elif head == 'wait':
            time.sleep(float(rest))
        elif head == 'shot':
            G.shot(rest)
        else:
            print('unknown step: ' + s)


def main():
    boot = sys.argv[1] if len(sys.argv) > 1 else 'desktop'
    script = sys.argv[2] if len(sys.argv) > 2 else ''
    G.stop()
    try:
        os.remove(G.SERIAL)
    except OSError:
        pass
    G.start('--iso' in sys.argv)
    if not G.wait_prompt():
        print('BOOT TIMEOUT')
    G.type_cmd(boot)
    time.sleep(3.0)
    if script:
        steps(script)
    G.stop()


if __name__ == '__main__':
    main()
