import socket, time
DUMP = r"I:\Files\CatOS-grub\build\gfx.dump"
s = socket.create_connection(('127.0.0.1', 4444), timeout=5)
f = s.makefile('rwb', buffering=0)
f.write(('pmemsave 0xA0000 64000 ' + DUMP.replace('\\','/') + '\n').encode())
time.sleep(0.6)
data = open(DUMP,'rb').read(64000)
for c,name in [(14,'yellow'),(3,'cyan'),(12,'lred'),(10,'lgreen'),(13,'lmag'),(9,'lblue')]:
    pts=[]
    for y in range(52,150):
        for x in range(0,320):
            if data[y*320+x]==c:
                pts.append((x,y))
    if pts:
        xs=[p[0] for p in pts]; ys=[p[1] for p in pts]
        print(name,c,'n=',len(pts),'x',min(xs),max(xs),'y',min(ys),max(ys),'sample',pts[:6],'...',pts[-4:])
    else:
        print(name,c,'none')
s.close()
