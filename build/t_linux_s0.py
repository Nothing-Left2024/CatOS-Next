"""S0 acceptance: run syscall_probe.ce, check Linux ABI gateway."""
import os, time, sys
HERE=os.path.dirname(os.path.abspath(__file__)); ROOT=os.path.dirname(HERE)
sys.path.insert(0,HERE)
os.environ['QRUN_ISO']='1'; os.environ['QRUN_IMAGE']=os.path.join(ROOT,'catos.iso')
import qrun as q
q.stop()
try: os.remove(q.SERIAL)
except OSError: pass
q.start()
# poll serial log for prompt, up to 180s
ok=False
for _ in range(360):
    try:
        if '[sh] prompt' in open(q.SERIAL,errors='replace').read(): ok=True; break
    except OSError: pass
    time.sleep(0.5)
print('prompt',ok,flush=True)
time.sleep(1)
q.type_cmd('run /bin/syscall_probe.ce')
time.sleep(3)
log=open(q.SERIAL,errors='replace').read()
for line in log.splitlines():
    if any(k in line for k in ('syscall_probe','HELLO_LINUX','write ret','getpid','unknown','expect -38')):
        print(line.strip(),flush=True)
faults=[l for l in log.splitlines() if '[exc]' in l or '[kill]' in l]
print('faults:', faults if faults else 'NONE',flush=True)
q.stop()
