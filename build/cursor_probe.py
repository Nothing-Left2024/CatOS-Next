#!/usr/bin/env python3
"""cursor_probe.py - verify the drawn pointer follows mouse_x()/mouse_y().

Boots CatOS, opens the desktop, parks the mouse, moves it to a few known
logical positions and diffs QEMU screendumps.  Only the software cursor
changes between two frames, so the bounding box of the changed pixels is
the pointer."""
import importlib.util, os, subprocess, sys, time

spec = importlib.util.spec_from_file_location('q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)
ROOT = q.ROOT
VGA = sys.argv[1] if len(sys.argv) > 1 else 'vmware'


def shot(name):
    p = os.path.join(ROOT, 'build', name)
    q.mon([f'screendump {p}'], 0.8)
    with open(p, 'rb') as f:
        assert f.readline().startswith(b'P6')
        line = f.readline()
        while line.startswith(b'#'):
            line = f.readline()
        w, h = map(int, line.split())
        f.readline()
        return w, h, f.read()


def diffbox(a, b, w, h):
    xs, ys = [], []
    for y in range(h):
        row = y * w * 3
        for x in range(w):
            i = row + x * 3
            if a[i:i+3] != b[i:i+3]:
                xs.append(x); ys.append(y)
    if not xs:
        return None
    return min(xs), min(ys), max(xs), max(ys)


q.stop()
try: os.remove(q.SERIAL)
except OSError: pass
args = [q.QEMU, '-kernel', os.path.join(ROOT, 'build', 'kernel.bin'), '-m', '64',
        '-display', 'none', '-vga', VGA, '-serial', 'file:' + q.SERIAL,
        '-monitor', 'tcp:127.0.0.1:4444,server,nowait', '-no-reboot',
        '-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') + ',format=vhdx,if=ide']
subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                 creationflags=q.DETACHED, close_fds=True)
print('boot', q.wait_prompt()); time.sleep(1)
q.type_cmd('desktop'); time.sleep(3)

q.mon(['mouse_move -300 -300'], 0.9)
time.sleep(0.6)
a = shot('cur_a.ppm')
q.mon(['mouse_move 100 60'], 0.6)
time.sleep(0.6)
b = shot('cur_b.ppm')
w, h, da = a
_, _, db = b
print('screen', w, h, 'diff box', diffbox(da, db, w, h))

q.mon(['mouse_move 60 40'], 0.6)
time.sleep(0.6)
c = shot('cur_c.ppm')
_, _, dc = c
print('diff box (100,60)->(160,100)', diffbox(db, dc, w, h))
print('serial tail:', open(q.SERIAL, errors='replace').read()[-200:].replace('\n', ' | '))
q.stop()
