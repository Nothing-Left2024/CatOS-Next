#!/usr/bin/env python3
"""regress.py - final ISO acceptance for v0.10.

Boots the real catos.iso (El Torito path, not -kernel), then checks:
  * add.ce exit codes (42 / 350) -- the ring3 stub / tagged-exit fix
  * execdemo: nested exec() argument passing and child exit codes
  * snake: runs and leaves with an exit code, no faults
  * cde_demo (legacy desktop widgets) runs and exits
  * desktop (v0.11 Win95 shell) launches and returns to the shell with Esc
  * COM1 free of [exc] / [kill]
  * the shell's full desktop interaction is covered by desk_full.py
"""
import os, sys, time, subprocess, importlib.util

spec = importlib.util.spec_from_file_location('q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)
ROOT = q.ROOT

results = []


def check(name, ok, detail=''):
    results.append((name, ok, detail))
    print(('PASS ' if ok else 'FAIL ') + name + ('  ' + detail if detail else ''))


q.stop()
try:
    os.remove(q.SERIAL)
except OSError:
    pass

args = [q.QEMU, '-m', '128',
        '-display', 'none',
        '-serial', 'file:' + q.SERIAL,
        '-monitor', 'tcp:127.0.0.1:4444,server,nowait',
        '-no-reboot', '-boot', 'order=d',
        '-cdrom', os.path.join(ROOT, 'catos.iso'),
        '-netdev', 'user,id=n0', '-device', 'pcnet,netdev=n0',
        '-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') + ',format=vhdx,if=ide']
subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                 creationflags=q.DETACHED, close_fds=True)
booted = q.wait_prompt(60)
check('iso boot', booted)

# --- add.ce exit codes -------------------------------------------------
q.type_cmd('run /bin/add.ce 30 12'); time.sleep(1.6)
scr = q.read_screen()
check('add 30+12 = 42', '[exit code: 42]' in scr)

q.type_cmd('run /bin/add.ce 100 250'); time.sleep(1.6)
scr = q.read_screen()
check('add 100+250 = 350', '[exit code: 350]' in scr)

# --- execdemo ----------------------------------------------------------
q.type_cmd('run /bin/execdemo.ce'); time.sleep(2.5)
scr = q.read_screen()
check('execdemo output', '42' in scr and '350' in scr, scr.replace('\n', ' | ')[-160:])

# --- snake -------------------------------------------------------------
q.type_cmd('run /bin/snake.ce'); time.sleep(3.0)
q.mon(['sendkey esc'], 0.5); time.sleep(1.6)
scr = q.read_screen()
check('snake exits', '[exit code:' in scr)

# --- cde_demo (legacy widgets) ----------------------------------------
q.type_cmd('run /bin/cde_demo.ce'); time.sleep(3.0)
q.mon(['sendkey esc'], 0.5); time.sleep(1.8)
scr = q.read_screen()
check('cde_demo exits', '[exit code:' in scr)

# --- desktop (Win95 shell) --------------------------------------------
q.type_cmd('desktop'); time.sleep(2.5)
q.mon(['screendump I:/Files/CatOS-grub/build/reg_desktop.ppm'], 0.8)
q.mon(['sendkey esc'], 0.5); time.sleep(1.8)
scr = q.read_screen()
check('desktop returns to shell', '[exit code:' in scr)

log = open(q.SERIAL, errors='replace').read()
faults = [l for l in log.splitlines() if '[exc]' in l or '[kill]' in l]
check('no faults on COM1', not faults, str(faults[:3]))

q.stop()
bad = [r for r in results if not r[1]]
print('\n%d/%d passed' % (len(results) - len(bad), len(results)))
sys.exit(1 if bad else 0)
