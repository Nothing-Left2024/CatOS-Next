#!/usr/bin/env python3
"""wm_test.py - v0.9 acceptance: overlapping windows, drag, pixel asserts.

Boots CatOS, runs /bin/win_demo.ce, drags the Counter window off the Notes
window with synthetic PS/2 input and compares framebuffer dumps:
  * before the drag the occluded region shows the top window (white/blue)
  * after the drag the same region shows the bottom window (yellow)
  * no [exc]/[kill] lines on COM1
"""
import os, sys, time, subprocess, importlib.util, hashlib

spec = importlib.util.spec_from_file_location('q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)
ROOT = q.ROOT

def dump(path):
    q.mon(['pmemsave 0xA0000 64000 I:/Files/CatOS-grub/' + path], 0.9)
    return open(os.path.join(ROOT, path), 'rb').read()

def colcount(d, x0, y0, x1, y1, color):
    n = tot = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            tot += 1
            if d[y * 320 + x] == color: n += 1
    return n, tot

q.stop()
try: os.remove(q.SERIAL)
except OSError: pass
args = [q.QEMU, '-kernel', os.path.join(ROOT, 'build', 'kernel.bin'), '-m', '64',
        '-display', 'none', '-serial', 'file:' + q.SERIAL,
        '-monitor', 'tcp:127.0.0.1:4444,server,nowait', '-no-reboot',
        '-netdev', 'user,id=n0', '-device', 'pcnet,netdev=n0',
        '-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') + ',format=vhdx,if=ide']
subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                 creationflags=q.DETACHED, close_fds=True)
print('boot', q.wait_prompt())
q.type_cmd('win_demo'); time.sleep(2.5)

a = dump('wm_a.dump')
print('dump A sha1', hashlib.sha1(a).hexdigest()[:8])

# Probe region (170..235, 70..100): Notes (topmost, z=3) covers it fully at
# start, Counter (z=2, white client area) sits underneath.
X0, Y0, X1, Y1 = 170, 70, 235, 100
nA, tot = colcount(a, X0, Y0, X1, Y1, 14)      # 14 = Notes yellow
print('before drag: yellow %.0f%%' % (100.0 * nA / tot))

# drag Notes (topmost) away to the lower-left: press its title bar at
# ~(220,32), then move -80/+96 in small steps -> Notes parks at (78,106)
q.mon(['mouse_move -600 -600'], 0.5)            # park the pointer at 0,0
for i in range(10):
    q.mon(['mouse_move 22 3'], 0.18)            # -> ~(220,30) title bar
q.mon(['mouse_button 1'], 0.35)
for i in range(8):
    q.mon(['mouse_move -10 12'], 0.22)
q.mon(['mouse_button 0'], 0.4)
time.sleep(0.8)

b = dump('wm_b.dump')
print('dump B sha1', hashlib.sha1(b).hexdigest()[:8])
nB, _ = colcount(b, X0, Y0, X1, Y1, 15)        # 15 = Counter white client
print('after drag : white  %.0f%%' % (100.0 * nB / tot))
nBy, _ = colcount(b, X0, Y0, X1, Y1, 14)
print('after drag : yellow  %.0f%%' % (100.0 * nBy / tot))

log = open(q.SERIAL, errors='replace').read()
faults = [l for l in log.splitlines() if '[exc]' in l or '[kill]' in l]
print('faults:', faults if faults else 'NONE')

ok = (nA / tot > 0.7) and (nBy / tot < 0.15) and (nB / tot > 0.45) and not faults
print('WM ACCEPTANCE:', 'PASS' if ok else 'FAIL')

# leave the demo: Esc returns to the shell
q.mon(['sendkey esc'], 0.4); time.sleep(1.5)
q.type_cmd('echo WM_DONE'); time.sleep(1.2)
scr = q.read_screen()
print('shell back:', 'WM_DONE' in scr)
q.stop()
sys.exit(0 if ok else 1)
