# shot.py - screendump the running QEMU guest to a PNG (real display pixels)
import socket, time, sys, zlib, struct

MON = ('127.0.0.1', 4444)

def mon(cmd, wait=0.6):
    s = socket.create_connection(MON, timeout=5)
    f = s.makefile('rwb', buffering=0)
    f.write((cmd + '\n').encode())
    time.sleep(wait)
    s.close()

def ppm_to_png(src, dst):
    d = open(src, 'rb').read()
    i = 2
    vals = []
    while len(vals) < 3:
        while d[i:i+1].isspace():
            i += 1
        j = i
        while d[j:j+1].isdigit():
            j += 1
        vals.append(int(d[i:j]))
        i = j
    w, h, mx = vals
    i += 1
    px = d[i:i+w*h*3]
    def ck(t, p):
        return struct.pack('>I', len(p)) + t + p + struct.pack('>I', zlib.crc32(t+p) & 0xffffffff)
    rows = b''.join(b'\x00' + px[y*w*3:(y+1)*w*3] for y in range(h))
    png = (b'\x89PNG\r\n\x1a\n' +
           ck(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
           ck(b'IDAT', zlib.compress(rows, 6)) + ck(b'IEND', b''))
    open(dst, 'wb').write(png)
    return w, h

if __name__ == '__main__':
    out = sys.argv[1] if len(sys.argv) > 1 else 'build/shot.png'
    tmp = 'I:/Files/CatOS-grub/build/_shot.ppm'
    mon('screendump ' + tmp, 0.9)
    print(ppm_to_png('build/_shot.ppm', out))
