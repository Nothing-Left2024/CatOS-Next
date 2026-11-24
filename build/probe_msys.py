import urllib.request, urllib.error
base = 'https://mirror.msys2.org/mingw/x86_64/mingw-w64-x86_64-qemu-'
found = []
for ver in ['10.0.0', '9.2.2', '9.2.1', '9.2.0', '9.1.0', '9.0.0', '8.2.4', '8.2.2', '8.2.1', '8.2.0']:
    for rel in ['1', '2', '3', '4']:
        url = f'{base}{ver}-{rel}-x86_64.pkg.tar.zst'
        try:
            req = urllib.request.Request(url, method='HEAD')
            r = urllib.request.urlopen(req, timeout=10)
            if r.status == 200:
                found.append(url)
                print('FOUND', url)
                break
        except urllib.error.HTTPError as e:
            if e.code != 404:
                print('HTTP', e.code, url)
        except Exception:
            pass
print('total found:', len(found))
