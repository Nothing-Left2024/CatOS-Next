#!/usr/bin/env python3
"""guest_test.py - boot the desktop, launch a GUI program from the desktop
terminal, screenshot the host window, then maximize / restore it and run a
widget-based program as well."""
import os, sys, time, subprocess, importlib.util, zlib, struct

spec = importlib.util.spec_from_file_location('q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)
ROOT = q.ROOT
OUT = os.path.join(ROOT, 'build')


def ppm2png(src, dst):
    d = open(src, 'rb').read()
    p = d.split(b'\n', 3); w, h = map(int, p[1].split()); raw = p[3]
    rows = bytearray()
    for y in range(h):
        rows.append(0); rows += raw[y*w*3:(y+1)*w*3]
    def ch(t, x):
        c = struct.pack('>I', len(x)) + t + x
        return c + struct.pack('>I', zlib.crc32(t + x) & 0xFFFFFFFF)
    open(dst, 'wb').write(b'\x89PNG\r\n\x1a\n' +
        ch(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
        ch(b'IDAT', zlib.compress(bytes(rows), 6)) + ch(b'IEND', b''))


def shot(name):
    q.mon(['screendump %s/%s.ppm' % (OUT.replace('\\', '/'), name)], 1.0)
    time.sleep(0.2)
    ppm2png(os.path.join(OUT, name + '.ppm'), os.path.join(OUT, name + '.png'))
    print('shot', name)


def park():
    q.mon(['mouse_move -900 -900'], 0.35)


def moveto(x, y):
    while x > 0:
        d = min(x, 18); q.mon(['mouse_move %d 0' % d], 0.05); x -= d
    while x < 0:
        d = max(x, -18); q.mon(['mouse_move %d 0' % d], 0.05); x -= d
    while y > 0:
        d = min(y, 18); q.mon(['mouse_move 0 %d' % d], 0.05); y -= d
    while y < 0:
        d = max(y, -18); q.mon(['mouse_move 0 %d' % d], 0.05); y -= d


SCALE = 1
POS = [160, 100]          # the pointer starts in the middle of the screen


def moveto(x, y):
    x *= SCALE; y *= SCALE
    while POS[0] != x:
        d = max(-18, min(18, x - POS[0]))
        q.mon(['mouse_move %d 0' % d], 0.05); POS[0] += d
    while POS[1] != y:
        d = max(-18, min(18, y - POS[1]))
        q.mon(['mouse_move 0 %d' % d], 0.05); POS[1] += d


def click(x, y):
    moveto(x, y)
    q.mon(['mouse_button 1'], 0.3)
    q.mon(['mouse_button 0'], 0.3)


def keys(seq):
    for k in seq:
        q.mon(['sendkey ' + k], 0.12)


q.stop()
open(q.SERIAL, 'w').close()
q.start()
print('boot', q.wait_prompt())
q.type_cmd('desktop')
time.sleep(2.5)
shot('g0_desktop')
# qemu doubles the mode13h framebuffer in screendumps, so the png width is
# not the mouse scale: the desktop reports whether it runs 320x200 or 640x400
SCALE = 1

# Start -> Terminal (hover starts on the first entry, one down = Terminal)
click(20, 188)
time.sleep(0.6)
keys(['down', 'ret'])
time.sleep(1.5)
shot('g1_term')

# a bare GUI program name: this was refused by the text shell before
q.type_cmd('/bin/gfxdemo.ce')
time.sleep(3.0)
shot('g2_guest')

# close the program window: the guest must quit cleanly, the desktop terminal
# must come back with the exit code
click(263, 8)
time.sleep(3.0)
shot('g3_close')

# no click: cde_guest_end() must hand the keyboard focus back to the
# terminal's input line by itself

# widget-based guest program: raw background band + CDE buttons
q.type_cmd('/bin/cde_demo.ce')
time.sleep(3.0)
shot('g4_cdedemo')

# click "Add Item" inside the scaled picture: (70,47) in the program's own
# 320x200 space lands at about (59,54) on screen
click(59, 54)
time.sleep(0.8)
shot('g5_click')

# and "Quit" at (70,108) -> about (59,105)
click(59, 105)
time.sleep(2.0)
shot('g6_quit')

print('--- serial faults ---')
log = open(q.SERIAL, errors='replace').read()
print([l for l in log.splitlines() if '[exc]' in l or '[kill]' in l] or 'NONE')
q.stop()
