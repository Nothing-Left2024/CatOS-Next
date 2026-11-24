#!/usr/bin/env python3
"""edit_test.py - acceptance for the flicker fix and the new "quit without
saving" paths of the nano-style editor.

  1. edit t.txt, type "hello"  -> the text must be on screen (a diff-based
     redraw that forgot to flush would leave the line blank)
  2. ^Q                        -> leaves and DROPS the changes
  3. cat t.txt                 -> still empty
  4. edit, type, ^X, ^Y        -> prompt appears, discard path
  5. edit, type, ^X, ^O        -> prompt appears, save path, cat shows text
"""
import os, sys, time, subprocess, importlib.util

spec = importlib.util.spec_from_file_location('q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)
ROOT = q.ROOT
fails = []


def check(name, ok, extra=''):
    print(('PASS ' if ok else 'FAIL ') + name + ('  ' + extra if extra else ''))
    if not ok:
        fails.append(name)


def screen():
    return q.read_screen()


def keys(seq, wait=0.18):
    for k in seq:
        q.mon(['sendkey ' + k], wait)


q.stop()
try:
    os.remove(q.SERIAL)
except OSError:
    pass
args = [q.QEMU, '-kernel', os.path.join(ROOT, 'build', 'kernel.bin'), '-m', '128',
        '-display', 'none', '-serial', 'file:' + q.SERIAL,
        '-monitor', 'tcp:127.0.0.1:4444,server,nowait', '-no-reboot',
        '-netdev', 'user,id=n0', '-device', 'pcnet,netdev=n0',
        '-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') + ',format=vhdx,if=ide']
subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                 creationflags=q.DETACHED, close_fds=True)
check('boot', q.wait_prompt())

try:
    q.type_cmd('rm t.txt'); time.sleep(0.8)
except Exception:
    pass

# ---- 1. typing shows up on screen ------------------------------------
q.type_cmd('edit t.txt'); time.sleep(1.4)
keys(['h', 'e', 'l', 'l', 'o'])
time.sleep(0.8)
scr = screen()
check('typing appears', 'hello' in scr)
check('modified marker', '[modified]' in scr)
check('key bar has ^Q', '^Q' in scr)

# ---- 2. ^Q drops the changes -----------------------------------------
q.mon(['sendkey ctrl-q'], 0.5); time.sleep(1.0)
scr = screen()
check('^Q message', 'changes dropped' in scr, scr.strip().splitlines()[-1] if scr.strip() else '')
q.type_cmd('cat t.txt'); time.sleep(1.2)
scr = screen()
check('^Q did not save', 'hello' not in scr)

# ---- 3. ^X then ^Y (discard) -----------------------------------------
q.type_cmd('edit t.txt'); time.sleep(1.4)
keys(['a', 'b', 'c'])
time.sleep(0.6)
q.mon(['sendkey ctrl-x'], 0.6); time.sleep(0.9)
scr = screen()
check('exit prompt shown', 'WITHOUT saving' in scr, scr.strip().splitlines()[-1] if scr.strip() else '')
q.mon(['sendkey ctrl-y'], 0.6); time.sleep(1.0)
scr = screen()
check('^Y leaves', 'changes dropped' in scr)
q.type_cmd('cat t.txt'); time.sleep(1.2)
check('^Y did not save', 'abc' not in screen())

# ---- 4. ^X then ^O (save) --------------------------------------------
q.type_cmd('edit t.txt'); time.sleep(1.4)
keys(['x', 'y', 'z'])
time.sleep(0.6)
q.mon(['sendkey ctrl-x'], 0.6); time.sleep(0.9)
q.mon(['sendkey ctrl-o'], 0.6); time.sleep(1.2)
scr = screen()
check('^O saves and exits', 'saved' in scr and 'bytes' in scr)
q.type_cmd('cat t.txt'); time.sleep(1.4)
check('saved content on disk', 'xyz' in screen())

log = open(q.SERIAL, errors='replace').read()
faults = [l for l in log.splitlines() if '[exc]' in l or '[kill]' in l]
check('no faults', not faults, str(faults[:3]))

q.stop()
print('\n%d failure(s)' % len(fails))
sys.exit(1 if fails else 0)
