import hashlib, urllib.request
h = hashlib.sha512(open(r'F:\qemu-w64-setup-20240812.exe','rb').read()).hexdigest()
print('actual  =', h)
try:
    exp = urllib.request.urlopen('https://qemu.weilnetz.de/w64/2024/qemu-w64-setup-20240812.sha512', timeout=30).read().decode()
    print('expected=', exp.strip()[:200])
    print('MATCH   =', exp.strip().split()[0].lower() == h)
except Exception as e:
    print('fetch fail:', e)
