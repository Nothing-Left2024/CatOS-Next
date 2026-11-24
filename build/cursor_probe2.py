#!/usr/bin/env python3
"""cursor_probe2.py - visual pointer check via VGA framebuffer dumps.

Uses pmemsave 0xA0000 (plain VGA mode 13h path).  Parks the pointer, moves
it in known steps and diffs the frames; only the software cursor changes,
so the diff bounding box is the pointer's before/after position."""
import importlib.util, os, subprocess, sys, time

spec = importlib.util.spec_from_file_location('q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)
ROOT = q.ROOT


def fb(name):
    p = os.path.join(ROOT, 'build', name)
    q.mon([f'pmemsave 0xA0000 64000 {p}'], 0.7)
    return open(p, 'rb').read()


def box(a, b):
    xs, ys = [], []
    for y in range(200):
        for x in range(320):
            i = y * 320 + x
            if a[i] != b[i]:
                xs.append(x); ys.append(y)
    return (min(xs), min(ys), max(xs), max(ys)) if xs else None


q.stop()
try: os.remove(q.SERIAL)
except OSError: pass
args = [q.QEMU, '-kernel', os.path.join(ROOT, 'build', 'kernel.bin'), '-m', '64',
        '-display', 'none', '-serial', 'file:' + q.SERIAL,
        '-monitor', 'tcp:127.0.0.1:4444,server,nowait', '-no-reboot',
        '-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') + ',format=vhdx,if=ide']
subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                 creationflags=q.DETACHED, close_fds=True)
print('boot', q.wait_prompt()); time.sleep(1)
q.type_cmd('desktop'); time.sleep(3)

q.mon(['mouse_move -300 -300'], 0.9)
time.sleep(0.8)
a = fb('c1.dump')
q.mon(['mouse_move 100 60'], 0.8)
time.sleep(0.8)
b = fb('c2.dump')
print('0,0 -> 100,60   diff', box(a, b))
q.mon(['mouse_move 50 40'], 0.8)
time.sleep(0.8)
c = fb('c3.dump')
print('100,60 -> 150,100 diff', box(b, c))
print('serial tail:', open(q.SERIAL, errors='replace').read()[-160:].replace('\n', ' | '))
q.stop()
