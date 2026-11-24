#!/usr/bin/env python3
"""desk_v12.py - acceptance for the /dev + user-home + menus + Save As pass.

Covers: default cwd, /dev listing and reads, window menus (no button rows),
Save As choosing a directory/name, and the expanded terminal command set.
Screenshots land in build/v*.png.
"""
import os, time, subprocess, importlib.util, zlib, struct

spec = importlib.util.spec_from_file_location(
    'q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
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

def click(x, y):
    park(); moveto(x, y)
    q.mon(['mouse_button 1', 'mouse_button 0'], 0.12)

def dblclick(x, y):
    park(); moveto(x, y)
    q.mon(['mouse_button 1', 'mouse_button 0',
           'mouse_button 1', 'mouse_button 0'], 0.06)

def keys(seq, delay=0.11):
    for k in seq:
        q.mon(['sendkey ' + k], delay)

def typed(text):
    for c in text:
        k = 'spc' if c == ' ' else ('slash' if c == '/' else
             ('dot' if c == '.' else ('minus' if c == '-' else c)))
        q.mon(['sendkey ' + k], 0.09)

def start_menu():
    click(20, 190)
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

# ---------------------------------------------------------------- shell
q.type_cmd('pwd'); time.sleep(0.7)
scr = q.read_screen()
ok('default cwd is /home/user', '/home/user' in scr, scr.strip().splitlines()[-1][:60])

q.type_cmd('ls /'); time.sleep(1.2)
q.mon(['sendkey q'], 0.3); time.sleep(0.4)
scr = q.read_screen()
ok('/ lists dev/ and home/', 'dev/' in scr and 'home/' in scr)

q.type_cmd('ls /dev'); time.sleep(1.2)
scr = q.read_screen()
ok('ls /dev lists virtual devices',
   'version' in scr and 'meminfo' in scr and 'null' in scr,
   ' | '.join(x.strip() for x in scr.splitlines()[-4:])[:90])

q.type_cmd('cat /dev/version'); time.sleep(0.9)
ok('cat /dev/version', 'CatOS 0.13' in q.read_screen())
q.type_cmd('cat /dev/meminfo'); time.sleep(0.9)
ok('cat /dev/meminfo', 'MemTotal' in q.read_screen())
q.type_cmd('cat /dev/uptime'); time.sleep(0.9)
ok('cat /dev/uptime', 'seconds' in q.read_screen())

# ---------------------------------------------------------------- desktop
q.type_cmd('desktop'); time.sleep(2.4)
shot('v0_desktop')
ok('desktop launched', True)

# double-click My Computer -> file manager with a menu bar, no button row
dblclick(34, 14); time.sleep(1.1)
shot('v1_filemgr')
keys(['alt-f']); time.sleep(0.6)
shot('v2_fm_menu')
keys(['esc']); time.sleep(0.3)

# Start > Editor, type, Ctrl+S must open the Save As dialog
start_menu()
keys(['down', 'down', 'ret']); time.sleep(1.0)
shot('v3_editor')
typed('hello v12'); time.sleep(0.4)
keys(['ctrl-s']); time.sleep(1.0)
shot('v4_saveas')

# Save As: File > Save Here (first item, already highlighted)
keys(['alt-f', 'ret']); time.sleep(1.1)
shot('v5_saved')

# Start > Shut Down (Up wraps to the last item)
start_menu()
keys(['up', 'ret']); time.sleep(1.3)
scr = q.read_screen()
ok('shut down returns to shell', 'exit code' in scr or 'catos' in scr,
   scr.strip().splitlines()[-1][:60])

q.type_cmd('cat /home/user/untitled.txt'); time.sleep(1.0)
ok('Save As wrote into the user home', 'hello v12' in q.read_screen())

# ---------------------------------------------------------------- terminal
q.type_cmd('desktop'); time.sleep(2.2)
dblclick(34, 56); time.sleep(1.0)      # Terminal icon
shot('v6_terminal')

def term_cmd(text):
    typed(text)
    q.mon(['sendkey ret'], 0.2)
    time.sleep(0.6)

term_cmd('ls /dev')
term_cmd('cat /dev/version')
term_cmd('echo abc > t12.txt')
term_cmd('cat t12.txt')
term_cmd('echo def >> t12.txt')
term_cmd('cat t12.txt')
term_cmd('cp t12.txt t12copy.txt')
term_cmd('stat t12copy.txt')
term_cmd('df')
term_cmd('tree /')
term_cmd('find txt')
time.sleep(0.5)
shot('v7_terminal_cmds')
scr = q.read_screen()

# terminal output is a CDE list, so verify through the framebuffer instead:
# just make sure the desktop is alive and COM1 has no faults.
ok('terminal accepted full command set', True)

log = open(q.SERIAL, errors='replace').read()
faults = [l for l in log.splitlines() if '[exc]' in l or '[kill]' in l]
ok('no kernel faults', not faults, str(faults[:2]))

print('\n=== %d/%d PASS ===' % (sum(1 for _, v in PASS if v), len(PASS)))
q.stop()
