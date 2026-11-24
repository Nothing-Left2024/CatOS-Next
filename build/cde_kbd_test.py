#!/usr/bin/env python3
"""cde_kbd_test.py - CDE 0.10 keyboard acceptance: Alt+letter menus,
accelerator activation and arrow navigation.

Boots CatOS, starts /bin/win_demo.ce, then drives the menu bar purely from
the keyboard (no mouse) and screenshots each step:
  cde_a      baseline window
  cde_altf   Alt+F opened the File menu
  cde_new    'N' accelerator chose File > New (menu closed, status changed)
  cde_down   Alt+H + Down moved the highlight onto the next item
  cde_esc    Esc closed the menu
Also checks COM1 for [exc]/[kill].
"""
import os, sys, time, subprocess, importlib.util, zlib, struct

spec = importlib.util.spec_from_file_location('q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)
ROOT = q.ROOT
OUT = os.path.join(ROOT, 'build')


def ppm2png(src, dst):
    data = open(src, 'rb').read()
    # P6\n<w> <h>\n255\n
    parts = data.split(b'\n', 3)
    assert parts[0] == b'P6', parts[0]
    w, h = [int(v) for v in parts[1].split()]
    raw = parts[3]
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        rows += raw[y * w * 3:(y + 1) * w * 3]

    def chunk(tag, d):
        c = struct.pack('>I', len(d)) + tag + d
        return c + struct.pack('>I', zlib.crc32(tag + d) & 0xFFFFFFFF)

    png = b'\x89PNG\r\n\x1a\n'
    png += chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(bytes(rows), 6))
    png += chunk(b'IEND', b'')
    open(dst, 'wb').write(png)


def shot(name, settle=0.7):
    ppm = os.path.join(OUT, name + '.ppm')
    q.mon([f'screendump I:/Files/CatOS-grub/build/{name}.ppm'], settle)
    time.sleep(0.25)
    ppm2png(ppm, os.path.join(OUT, name + '.png'))
    return ppm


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
q.type_cmd('desktop')
time.sleep(2.5)
shot('cde_a')

q.mon(['sendkey alt-f'], 0.7)
time.sleep(0.7)
shot('cde_altf')

q.mon(['sendkey n'], 0.6)
time.sleep(0.8)
shot('cde_new')

q.mon(['sendkey alt-h'], 0.7)
time.sleep(0.6)
shot('cde_alth')
q.mon(['sendkey down'], 0.6)
time.sleep(0.6)
shot('cde_down')
q.mon(['sendkey esc'], 0.6)
time.sleep(0.6)
shot('cde_esc')

log = open(q.SERIAL, errors='replace').read()
faults = [l for l in log.splitlines() if '[exc]' in l or '[kill]' in l]
print('faults:', faults if faults else 'NONE')

q.mon(['sendkey esc'], 0.4)
time.sleep(1.5)
q.type_cmd('echo KBD_DONE')
time.sleep(1.2)
print('shell back:', 'KBD_DONE' in q.read_screen())
q.stop()
