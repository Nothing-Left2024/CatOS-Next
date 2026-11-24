#!/usr/bin/env python3
"""btnettest.py - boot CatOS, run one command and print screen + serial tail.
usage: python build/btnettest.py "nettest" [wait]"""
import os, sys, time, importlib.util

spec = importlib.util.spec_from_file_location(
    'q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)

cmd = sys.argv[1] if len(sys.argv) > 1 else 'curl http://10.0.2.2:8080/test.txt'
wait = float(sys.argv[2]) if len(sys.argv) > 2 else 8.0

q.stop()
try: os.remove(q.SERIAL)
except OSError: pass
q.start()
print('boot:', q.wait_prompt(60))
time.sleep(0.5)
q.type_cmd(cmd)
time.sleep(wait)
print('---------------- screen ----------------')
print(q.read_screen())
print('---------------- serial ----------------')
try:
    txt = open(q.SERIAL, 'r', errors='replace').read()
    print('\n'.join(txt.splitlines()[-45:]))
except OSError as e:
    print('no serial:', e)
q.stop()
