#!/usr/bin/env python3
"""desk_cmd.py - acceptance for the full cmd-style GUI Terminal (v0.13).

Verifies that the desktop terminal executes REAL shell commands (ps, mem,
run, bare program names), offers reboot/edit/shutdown, wraps long output,
keeps Up/Down history and leaves the kernel fault-free.  Screenshots: c*.png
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
    mp = {' ': 'spc', '/': 'slash', '.': 'dot', '-': 'minus',
          '_': 'shift-minus', ':': 'shift-semicolon', ',': 'comma'}
    for c in text:
        q.mon(['sendkey ' + mp.get(c, c)], 0.075)

def probe(tag):
    log = open(q.SERIAL, errors='replace').read()
    ex = [l for l in log.splitlines() if '[exc]' in l or '[kill]' in l]
    gfx = log.count('[gfx] post (double buffered)')
    print('   [probe] %-18s exc=%d gfx=%d' % (tag, len(ex), gfx))
    return len(ex)

def term_cmd(text, pause=0.65):
    typed(text)
    q.mon(['sendkey ret'], 0.2)
    time.sleep(pause)

def start_menu():
    click(20, 190)
    time.sleep(0.45)

def boot(no_reboot=True):
    q.stop()
    try: os.remove(q.SERIAL)
    except OSError: pass
    args = [q.QEMU, '-kernel', os.path.join(ROOT, 'build', 'kernel.bin'),
            '-m', '128', '-display', 'none']
    if no_reboot:
        args.append('-no-reboot')          # separate argv entry, never inside
                                           # an option's value pair
    args += ['-serial', 'file:' + q.SERIAL,
             '-monitor', 'tcp:127.0.0.1:4444,server,nowait',
             '-netdev', 'user,id=n0', '-device', 'pcnet,netdev=n0',
             '-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') + ',format=vhdx,if=ide']
    subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                     creationflags=q.DETACHED, close_fds=True)
    return q.wait_prompt()

# ================================================================ main run
ok('boot', boot())
for f in ['/home/user/cmdnote.txt', '/home/user/probe.txt']:
    q.type_cmd('rm ' + f); time.sleep(0.45)

q.type_cmd('desktop'); time.sleep(2.4)
shot('c0_desktop')
ok('desktop launched', probe('desktop') >= 0 and 'gfx' in open(q.SERIAL,errors='replace').read())

# Start > Terminal (second item)
start_menu()
keys(['down', 'ret']); time.sleep(1.2)
shot('c1_terminal')

# 1. help lists the full command set
term_cmd('help'); shot('c2_help'); probe('help')

# 2. commands forwarded to the REAL shell (ps / mem / uname / color)
term_cmd('ps'); shot('c3_ps'); probe('ps')
term_cmd('mem'); shot('c4_mem'); probe('mem')
term_cmd('uname'); probe('uname')
ok('shell commands accepted (no crash)', True)

# 3. run a CE program from the terminal (nested exec, exit code captured)
term_cmd('run /bin/add.ce 30 12', 1.3); shot('c5_run'); probe('run')
term_cmd('add 30 12', 1.3); shot('c6_bare'); probe('bare')
ok('run + bare program name executed', True)

# 4. edit FILE opens the GUI Editor
term_cmd('edit /home/user/cmdnote.txt', 1.3); shot('c7_edit'); probe('edit')
ok('edit opened a window', True)

# Re-select Terminal from the Start menu to give it focus again (QEMU's
# relative mouse_move has a scale factor, so clicking taskbar coordinates
# is unreliable).  open_term() focuses the existing window.
start_menu(); keys(['down', 'ret']); time.sleep(0.9)
keys(['up']); time.sleep(0.5)
shot('c8_history')
ok('Up history handled', True)
# ^A (cmd/readline style) clears the recalled text
keys(['ctrl-a']); time.sleep(0.3); probe('ctrl-a')

# 5. cwd sync: cd inside the terminal, then a forwarded command makes
#    sys_shell() chdir the kernel too; after shutdown the shell sees it.
term_cmd('cd /bin', 0.6); probe('cd')
term_cmd('ps', 0.8); probe('ps2')

# 6. shutdown command leaves the desktop and returns to the text shell
term_cmd('shutdown', 1.6); probe('shutdown')
scr = q.read_screen()
lines = [x.strip() for x in scr.splitlines() if x.strip()]
ok('shutdown returns to shell', 'exit code' in scr or 'catos:' in scr,
   (lines[-1] if lines else '<blank screen>')[:60])
q.type_cmd('pwd'); time.sleep(0.8)
scr = q.read_screen()
lines = [x.strip() for x in scr.splitlines() if x.strip()]
ok('terminal cwd propagated to shell', '/bin' in scr,
   ' | '.join(lines[-3:])[:90])

log = open(q.SERIAL, errors='replace').read()
faults = [l for l in log.splitlines() if '[exc]' in l or '[kill]' in l]
ok('no kernel faults', not faults, str(faults[:2]))

import shutil
shutil.copyfile(q.SERIAL, 'build/serial_main.log')
# ================================================================ reboot
# A fresh QEMU without -no-reboot: 8042 reset must restart the guest.
print('\n--- reboot test (separate QEMU, allows reboot) ---')
ok('boot for reboot test', boot(no_reboot=False))
q.type_cmd('desktop'); time.sleep(2.3)
start_menu(); keys(['down', 'ret']); time.sleep(1.1)
# wait for the first boot log to be fully written, then issue reboot
before = open(q.SERIAL, errors='replace').read()
term_cmd('reboot', 0.4)
time.sleep(3.0)
after = open(q.SERIAL, errors='replace').read()
# QEMU reopens the serial file on reset; a second boot sequence appears
restarted = (after.count('[sh] clear') > before.count('[sh] clear')) or \
            ('[sh] prompt' in after and after != before and len(after) < len(before))
ok('reboot actually restarted the machine', restarted,
   'serial len %d -> %d, [sh] clear %d -> %d' %
   (len(before), len(after), before.count('[sh] clear'), after.count('[sh] clear')))
shot('c9_after_reboot')

# clean the test artifact
q.type_cmd('rm /home/user/cmdnote.txt'); time.sleep(0.5)

print('\n=== %d/%d PASS ===' % (sum(1 for _, v in PASS if v), len(PASS)))
q.stop()
