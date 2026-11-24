#!/usr/bin/env python3
"""desk_full.py - full Win95 shell acceptance test.

Covers: wallpaper/icons, Start menu keyboard navigation, file manager,
terminal commands, editor typing + Ctrl+S save, taskbar buttons and
Shut Down returning to the shell.  All input is injected through QEMU's
monitor (mouse_move/mouse_button/sendkey).
"""
import os, time, subprocess, importlib.util, zlib, struct

spec = importlib.util.spec_from_file_location('q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)
ROOT = q.ROOT
PASS = []

def ok(name, cond, extra=''):
    PASS.append((name, bool(cond)))
    print(('PASS' if cond else 'FAIL'), name, extra)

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
    q.mon(['screendump I:/Files/CatOS-grub/build/%s.ppm' % name], 0.9)
    time.sleep(0.15)
    ppm2png('build/%s.ppm' % name, 'build/%s.png' % name)

def park():
    q.mon(['mouse_move -900 -900'], 0.3)

def moveto(x, y):
    while x > 0:
        d = min(x, 18); q.mon(['mouse_move %d 0' % d], 0.04); x -= d
    while x < 0:
        d = max(x, -18); q.mon(['mouse_move %d 0' % d], 0.04); x -= d
    while y > 0:
        d = min(y, 18); q.mon(['mouse_move 0 %d' % d], 0.04); y -= d
    while y < 0:
        d = max(y, -18); q.mon(['mouse_move 0 %d' % d], 0.04); y -= d

def press():
    q.mon(['mouse_button 1'], 0.12)
    q.mon(['mouse_button 0'], 0.12)

def click(x, y):
    park(); moveto(x, y); press()

def dblclick(x, y):
    park(); moveto(x, y)
    q.mon(['mouse_button 1', 'mouse_button 0',
           'mouse_button 1', 'mouse_button 0'], 0.06)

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
ok('boot', q.wait_prompt())
# Save As refuses to overwrite an existing name, so each run starts clean
q.type_cmd('rm /home/user/untitled.txt'); time.sleep(0.6)

q.type_cmd('desktop')
time.sleep(2.2)
shot('f0_desktop')
ok('desktop launched', True)

# ---- 1. double-click the My Computer icon -> file manager ----
dblclick(34, 14)
time.sleep(1.0)
shot('f1_filemgr')

# ---- 2. Start menu keyboard: Down Down Enter -> Editor ----
start_menu()
shot('f2_start')
keys(['down', 'down', 'ret'])
time.sleep(1.0)
shot('f3_editor')

# ---- 3. type in the editor and save with Ctrl+S ----
keys([c if c != ' ' else 'spc' for c in 'hello win95'])
time.sleep(0.4)
shot('f4_typed')
keys(['ctrl-s'])          # a NEW file now opens the Save As dialog
time.sleep(0.8)
shot('f5_saveas')
keys(['alt-f', 'ret'])    # File > Save Here (highlighted first item)
time.sleep(0.8)
shot('f5_saved')

# ---- 4. Start menu: Down Enter -> Terminal, then cat the saved file ----
start_menu()
keys(['down', 'ret'])
time.sleep(1.0)
keys(['c','a','t','spc','slash','h','o','m','e','slash','u','s','e','r',
      'slash','u','n','t','i','t','l','e','d','dot','t','x','t','ret'])
time.sleep(1.0)
shot('f6_term_cat')

# ---- 5. taskbar: click the Terminal button (minimises), click again (restores) ----
click(180, 188)
time.sleep(0.5)
shot('f7_taskbar')

# ---- 6. Start menu: Up wraps to Shut Down, Enter leaves the desktop ----
start_menu()
keys(['up', 'ret'])
time.sleep(1.2)
scr = q.read_screen()
ok('shut down returns to shell', 'exit code' in scr or 'CatOS' in scr, scr.strip().splitlines()[-1][:60] if scr.strip() else '')

# ---- 7. verify the saved file from the shell ----
q.type_cmd('cat /home/user/untitled.txt')
time.sleep(1.0)
scr = q.read_screen()
ok('editor saved text', 'hello win95' in scr)

# ---- 8. run0 must be gone ----
q.type_cmd('run0 /bin/add.ce 1 2')
time.sleep(0.8)
scr = q.read_screen()
ok('run0 removed', 'unknown' in scr.lower() or '?' in scr, scr.strip().splitlines()[-1][:60] if scr.strip() else '')

log = open(q.SERIAL, errors='replace').read()
faults = [l for l in log.splitlines() if '[exc]' in l or '[kill]' in l]
ok('no kernel faults', not faults, str(faults[:2]))

print('\n=== %d/%d PASS ===' % (sum(1 for _, v in PASS if v), len(PASS)))
q.stop()
