#!/usr/bin/env python3
"""netverify.py - run a list of curl commands in one CatOS session and print
the screen after each one."""
import os, sys, time, importlib.util

spec = importlib.util.spec_from_file_location(
    'q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)

cmds = sys.argv[1:] or [
    'curl http://10.0.2.2:8080/test.txt',
    'curl 10.0.2.2:8080/test.txt',
    'curl neverssl.com',
]

q.stop()
try: os.remove(q.SERIAL)
except OSError: pass
q.start()
print('boot:', q.wait_prompt(60))
time.sleep(0.5)
for cmd in cmds:
    q.type_cmd('cls')
    time.sleep(0.5)
    q.type_cmd(cmd)
    time.sleep(9)
    print('\n=========== %s ===========' % cmd)
    print(q.read_screen())
q.stop()
