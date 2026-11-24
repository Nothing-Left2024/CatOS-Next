#!/usr/bin/env python3
"""desk_test.py - Win95 shell acceptance: screenshot the desktop, open the
Start menu, launch Terminal / Editor and dump the framebuffer at each step."""
import os, sys, time, subprocess, importlib.util, zlib, struct

spec = importlib.util.spec_from_file_location('q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)
ROOT = q.ROOT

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
    q.mon(['screendump I:/Files/CatOS-grub/build/%s.ppm' % name], 1.0)
    time.sleep(0.2)
    ppm2png('build/%s.ppm' % name, 'build/%s.png' % name)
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

def click(x, y):
    park(); moveto(x, y)
    q.mon(['mouse_button 1'], 0.3)
    q.mon(['mouse_button 0'], 0.3)

def keys(seq):
    for k in seq:
        q.mon(['sendkey ' + k], 0.12)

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
print('boot', q.wait_prompt())
q.type_cmd('desktop')
time.sleep(2.5)
shot('d0_desktop')

# Start button at ~(20,188)
click(20, 188)
time.sleep(0.6)
shot('d1_start')

# "Terminal" is the second Start-menu row.  Use the keyboard so the test
# does not depend on the menu height (which shrank with the 8x12 font).
keys(['down', 'ret'])
time.sleep(1.2)
shot('d2_term')

keys(['l', 's', 'spc', 'slash', 'b', 'i', 'n', 'ret'])
time.sleep(1.0)
shot('d3_ls')

print('--- serial faults ---')
log = open(q.SERIAL, errors='replace').read()
print([l for l in log.splitlines() if '[exc]' in l or '[kill]' in l] or 'NONE')
q.stop()
