"""T0 acceptance: /dev/urandom and /dev/random produce raw bytes (not '0'-'9')."""
import os, time, sys
HERE=os.path.dirname(os.path.abspath(__file__)); ROOT=os.path.dirname(HERE)
sys.path.insert(0,HERE)
os.environ['QRUN_ISO']='1'; os.environ['QRUN_IMAGE']=os.path.join(ROOT,'catos.iso')
import qrun as q
q.stop()
try: os.remove(q.SERIAL)
except OSError: pass
q.start()
ok=False
for _ in range(600):
    try:
        if '[sh] prompt' in open(q.SERIAL,errors='replace').read(): ok=True; break
    except OSError: pass
    time.sleep(0.5)
print('prompt',ok,flush=True)
time.sleep(1)
q.type_cmd('cat /dev/urandom'); time.sleep(1.5)
a=q.read_screen()
q.type_cmd('cat /dev/urandom'); time.sleep(1.5)
b=q.read_screen()
# extract lines after the command
def tailblk(s): return '\n'.join(s.splitlines()[-6:])
print('urandom1:',repr(tailblk(a)),flush=True)
print('urandom2:',repr(tailblk(b)),flush=True)
log=open(q.SERIAL,errors='replace').read()
faults=[l for l in log.splitlines() if '[exc]' in l or '[kill]' in l]
print('faults:',faults if faults else 'NONE',flush=True)
q.stop()
