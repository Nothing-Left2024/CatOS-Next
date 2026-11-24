import io
p = r'I:\Files\CatOS-grub\src\usb.c'
s = io.open(p, encoding='utf-8').read()
bad = 'ucom("\n");'
good = 'ucom("\\n");'
n = s.count(bad)
s = s.replace(bad, good)
io.open(p, 'w', encoding='utf-8').write(s)
print('fixed', n)
