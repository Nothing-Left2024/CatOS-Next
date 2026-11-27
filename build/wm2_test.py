#!/usr/bin/env python3
"""wm2_test.py - window-manager acceptance test for the CDE desktop (0.19).

Covers the Win95-style interactions:
  * caption buttons: minimise -> taskbar restore, maximise -> restore
  * double-click caption toggles maximise/restore
  * dragging a caption off-screen leaves a grabbable strip (win_clamp)
  * close button releases the window; taskbar button disappears

All input is injected through QEMU's monitor; each step is screenshotted.
"""
import os, time, subprocess, importlib.util, zlib, struct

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
    q.mon(['screendump %s/%s.ppm' % (OUT.replace('\\', '/'), name)], 0.9)
    time.sleep(0.15)
    ppm2png(os.path.join(OUT, name + '.ppm'), os.path.join(OUT, name + '.png'))
    print('shot', name)


SCALE = 1
POS = [160, 100]          # QEMU pointer starts centred in a 320x200 screen


def park():
    pass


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
    q.mon(['mouse_button 1'], 0.2)
    q.mon(['mouse_button 0'], 0.2)


def dblclick(x, y):
    moveto(x, y)
    q.mon(['mouse_button 1'], 0.08)
    q.mon(['mouse_button 0'], 0.08)
    q.mon(['mouse_button 1'], 0.08)
    q.mon(['mouse_button 0'], 0.08)


def drag(x0, y0, x1, y1):
    moveto(x0, y0)
    q.mon(['mouse_button 1'], 0.2)
    moveto(x1, y1)
    q.mon(['mouse_button 0'], 0.25)


def keys(seq, delay=0.12):
    for k in seq:
        q.mon(['sendkey ' + k], delay)


def start_menu():
    click(20, 188)
    time.sleep(0.4)


q.stop()
try: os.remove(q.SERIAL)
except OSError: pass
args = [q.QEMU, '-kernel', os.path.join(ROOT, 'build', 'kernel.bin'), '-m', '128',
        '-display', 'none', '-serial', 'file:' + q.SERIAL,
        '-monitor', 'tcp:127.0.0.1:4444,server,nowait', '-no-reboot',
        '-netdev', 'user,id=n0', '-device', 'pcnet,netdev=n0',
        '-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') + ',format=vhdx,if=ide']
subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                 creationflags=q.DETACHED, close_fds=True)
assert q.wait_prompt(), 'boot failed'
q.type_cmd('desktop')
time.sleep(2.5)
shot('w0_desktop')

# Start menu -> Terminal (first entry after separator)
start_menu()
keys(['down', 'ret'])
time.sleep(1.2)
shot('w1_term')

# Terminal: x=8, cw=300 -> right edge ~310; caption buttons at
# close~299, max~289, min~279 (y~8).
click(282, 14)                    # minimise
time.sleep(0.6)
shot('w2_minimized')
click(103, 188)                  # taskbar restore
time.sleep(0.6)
shot('w3_restored')

click(293, 14)                    # maximise
time.sleep(0.6)
shot('w4_maximized')
click(293, 14)                    # restore
time.sleep(0.6)
shot('w5_restored2')

dblclick(150, 14)                 # double-click caption -> maximise
time.sleep(0.7)
shot('w6_dbl_max')
moveto(160, 100); time.sleep(0.5)
dblclick(150, 14)                 # -> restore (no drag)
time.sleep(0.7)
shot('w7_dbl_restore')

# now restored: drag caption off bottom-right, a strip must stay grabbable
drag(150, 14, 340, 260)
time.sleep(0.5)
shot('w8_drag_out')
drag(280, 178, 120, 60)          # grab the clamped strip back
time.sleep(0.5)
shot('w9_drag_back')

click(303, 14)                    # close (restored geometry)
time.sleep(0.8)
shot('w10_closed')

log = open(q.SERIAL, errors='replace').read()
faults = [l for l in log.splitlines() if '[exc]' in l or '[kill]' in l]
print('--- serial faults ---')
print(faults or 'NONE')
q.stop()
