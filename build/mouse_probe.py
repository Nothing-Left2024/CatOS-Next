#!/usr/bin/env python3
"""mouse_probe.py - read the driver's m_x/m_y globals while feeding PS/2 deltas.

Boots CatOS, opens the CDE desktop, parks the pointer at 0,0 and then moves
it by known amounts, dumping the driver state after each step.
"""
import os, re, subprocess, sys, time, importlib.util

spec = importlib.util.spec_from_file_location('q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)
ROOT = q.ROOT

M_X, M_Y, M_B, M_DX, M_DY = 0x0105bd50, 0x0105bd4c, 0x018d0d48, 0x018d0d44, 0x018d0d40


def read_mem(addr, n=4):
    path = os.path.join(ROOT, 'build', 'mprobe.bin')
    q.mon([f'pmemsave 0x{addr:x} {n * 4} I:/Files/CatOS-grub/build/mprobe.bin'], 0.35)
    try:
        d = open(path, 'rb').read()
    except OSError:
        return []
    vals = []
    for i in range(0, len(d), 4):
        v = int.from_bytes(d[i:i + 4], 'little')
        if v >= 0x80000000:
            v -= 0x100000000
        vals.append(v)
    return vals


def state(tag):
    mx = read_mem(M_X, 1)
    my = read_mem(M_Y, 1)
    btn = read_mem(M_B, 1)
    print(f'{tag:22s} x={mx[0] if mx else "?"} y={my[0] if my else "?"} btn={btn[0] if btn else "?"}')
    return (mx[0] if mx else None, my[0] if my else None)


q.stop()
try:
    os.remove(q.SERIAL)
except OSError:
    pass
args = [q.QEMU, '-kernel', os.path.join(ROOT, 'build', 'kernel.bin'), '-m', '64',
        '-display', 'none', '-serial', 'file:' + q.SERIAL,
        '-monitor', 'tcp:127.0.0.1:4444,server,nowait', '-no-reboot',
        '-netdev', 'user,id=n0', '-device', 'pcnet,netdev=n0',
        '-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') + ',format=vhdx,if=ide']
subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                 creationflags=q.DETACHED, close_fds=True)
print('boot', q.wait_prompt())
time.sleep(1)
q.type_cmd('desktop')
time.sleep(2.5)

state('after desktop')
q.mon(['mouse_move -2000 -2000'], 0.5)
state('parked')
for i in range(10):
    q.mon(['mouse_move 1 0'], 0.12)
state('after 10x(+1,0)')

q.mon(['mouse_button 1'], 0.2)
state('left down')
q.mon(['mouse_button 0'], 0.2)
state('left up')

for i in range(5):
    q.mon(['mouse_move 20 10'], 0.12)
state('after 5x(+20,+10)')

q.mon(['mouse_move -60 0'], 0.2)
state('after (-60,0)')

q.mon(['mouse_move 0 -40'], 0.2)
state('after (0,-40)')
print('===== serial tail =====')
try:
    print(open(q.SERIAL, errors='replace').read()[-800:])
except OSError:
    pass
q.stop()
