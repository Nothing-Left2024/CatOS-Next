#!/usr/bin/env python3
"""netcap.py - boot CatOS with a QEMU net filter-dump, run one command, then
decode the captured Ethernet/IPv4/TCP frames (ports, flags, checksums)."""
import os, sys, time, struct, subprocess, importlib.util

spec = importlib.util.spec_from_file_location(
    'q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)

cmd = sys.argv[1] if len(sys.argv) > 1 else 'curl http://10.0.2.2:8080/test.txt'
wait = float(sys.argv[2]) if len(sys.argv) > 2 else 8.0
pcap = os.path.join(q.ROOT, 'build', 'net.pcap')
q.stop()
for f in (q.SERIAL, pcap):
    try: os.remove(f)
    except OSError: pass

args = [q.QEMU, '-kernel', os.path.join(q.ROOT, 'build', 'kernel.bin'),
        '-m', '256', '-display', 'none', '-serial', 'file:' + q.SERIAL,
        '-monitor', 'tcp:127.0.0.1:4444,server,nowait', '-no-reboot',
        '-cdrom', os.path.join(q.ROOT, 'catos.iso'),
        '-netdev', 'user,id=n0',
        '-device', 'pcnet,netdev=n0',
        '-object', 'filter-dump,id=f1,netdev=n0,file=' + pcap,
        '-drive', 'file=' + os.path.join(q.ROOT, 'disk.vhdx') + ',format=vhdx,if=ide']
subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                 creationflags=q.DETACHED, close_fds=True)
print('boot:', q.wait_prompt(60))
time.sleep(0.4)
q.type_cmd(cmd)
time.sleep(wait)
print(q.read_screen())
q.stop()

def cksum(data):
    if len(data) & 1: data += b'\0'
    s = 0
    for i in range(0, len(data), 2):
        s += (data[i] << 8) | data[i+1]
    while s >> 16: s = (s & 0xFFFF) + (s >> 16)
    return s

try:
    d = open(pcap, 'rb').read()
except OSError:
    print('no pcap'); sys.exit()

magic = struct.unpack('<I', d[:4])[0]
print('\n==== pcap magic %08x size %d ====' % (magic, len(d)))
off = 24
n = 0
while off + 16 <= len(d):
    ts, tu, incl, orig = struct.unpack('<IIII', d[off:off+16])
    off += 16
    frame = d[off:off+incl]; off += incl
    n += 1
    if len(frame) < 14: continue
    et = struct.unpack('!H', frame[12:14])[0]
    info = 'frame %d len=%d ethertype=%04x' % (n, incl, et)
    if et == 0x0800 and len(frame) >= 34:
        ip = frame[14:]
        ihl = (ip[0] & 15) * 4
        tot = struct.unpack('!H', ip[2:4])[0]
        proto = ip[9]
        src = '.'.join(str(b) for b in ip[12:16])
        dst = '.'.join(str(b) for b in ip[16:20])
        info += ' ip %s->%s proto=%d tot=%d ipck=%04x' % (
            src, dst, proto, tot, struct.unpack('!H', ip[10:12])[0])
        ipck = cksum(ip[:ihl])
        info += ' ipck_calc=%04x' % ipck
        if proto == 6 and len(ip) >= ihl + 20:
            t = ip[ihl:]
            sport, dport = struct.unpack('!HH', t[0:4])
            seq, ack = struct.unpack('!II', t[4:12])
            thl = (t[12] >> 4) * 4
            flags = t[13]
            win = struct.unpack('!H', t[14:16])[0]
            ck = struct.unpack('!H', t[16:18])[0]
            seg = t[:tot - ihl] if tot - ihl <= len(t) else t
            pseudo = ip[12:20] + b'\0\x06' + struct.pack('!H', len(seg))
            calc = cksum(pseudo + seg)
            info += ' TCP %d->%d flags=%02x seq=%08x ack=%08x win=%d ck=%04x calc=%04x %s' % (
                sport, dport, flags, seq, ack, win, ck, calc,
                'OK' if calc == 0xFFFF else 'BAD')
        elif proto == 17 and len(ip) >= ihl + 8:
            u = ip[ihl:]
            sport, dport = struct.unpack('!HH', u[0:4])
            info += ' UDP %d->%d' % (sport, dport)
    print(info)
print('packets:', n)
