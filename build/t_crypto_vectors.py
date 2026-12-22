"""T0 crypto vector checks: compile crypto/*.c on host, compare with Python.
Run: python build/t_crypto_vectors.py
"""
import os, subprocess, sys, hashlib, hmac, tempfile
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(HERE)
CC = None
for c in [r'C:/mingw64/mingw64/bin/gcc.exe', r'L:/mingw64/mingw64/bin/gcc.exe', 'gcc']:
    if shutil_which(c) if False else os.path.exists(c): CC = c; break
if not CC:
    for d in ['C:/mingw64/mingw64/bin','L:/mingw64/mingw64/bin']:
        p = os.path.join(d,'gcc.exe')
        if os.path.exists(p): CC = p; break
if not CC: print('NO_GCC'); sys.exit(1)

srcs = [os.path.join(ROOT,'src','crypto','sha256.c'),
        os.path.join(ROOT,'src','crypto','hmac_hkdf.c'),
        os.path.join(ROOT,'src','crypto','chacha20.c'),
        os.path.join(ROOT,'src','crypto','x25519.c'),
        os.path.join(ROOT,'src','crypto','bignum.c'),
        os.path.join(ROOT,'src','crypto','rsa.c'),
        os.path.join(ROOT,'src','crypto','base64.c')]
test = os.path.join(HERE,'t_crypto_all.c')
with open(test,'w') as f:
    f.write(r'''#include "crypto.h"
#include <stdio.h>
#include <string.h>
static void ph(const uint8_t*b,int n){for(int i=0;i<n;i++)printf("%02x",b[i]);printf("\n");}
int main(void){
 uint8_t o[64];
 sha256((const uint8_t*)"abc",3,o);printf("sha256 ");ph(o,32);
 const char *k="key",*m="The quick brown fox jumps over the lazy dog";
 hmac_sha256((const uint8_t*)k,3,(const uint8_t*)m,strlen(m),o);printf("hmac ");ph(o,32);
 uint8_t ikm[22],salt[13],info[10];
 for(int i=0;i<22;i++)ikm[i]=0x0b;for(int i=0;i<13;i++)salt[i]=i;for(int i=0;i<10;i++)info[i]=0xf0+i;
 uint8_t prk[32],okm[42];hkdf_extract(salt,13,ikm,22,prk);printf("prk ");ph(prk,32);
 hkdf_expand(prk,info,10,okm,42);printf("okm ");ph(okm,42);
 /* chacha20-poly1305 RFC 8439 2.8.2 */
 uint8_t key[32],nonce[12],aad[12],cipher[160],tag[16],back[160];
 for(int i=0;i<32;i++)key[i]=0x80+i;
 uint8_t nc[12]={7,0,0,0,0x40,0x41,0x42,0x43,0x44,0x45,0x46,0x47};memcpy(nonce,nc,12);
 for(int i=0;i<12;i++)aad[i]=0x50+i;
 const char *plain="Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
 int pl=strlen(plain);
 chacha20_poly1305_encrypt(key,nonce,aad,12,(const uint8_t*)plain,cipher,pl,tag);
 printf("cipher ");ph(cipher,pl);printf("tag ");ph(tag,16);
 int r=chacha20_poly1305_decrypt(key,nonce,aad,12,cipher,back,pl,tag);
 printf("decok %d\n",r==0&&memcmp(back,plain,pl)==0);
 /* X25519: scalar=1, base=9 -> 2fe57da3... */
 uint8_t sk[32]={0};sk[0]=1;uint8_t xo[32];
 x25519_base(xo,sk);printf("x25519 ");ph(xo,32);
 /* X25519 shared secret agreement */
 uint8_t a[32],b[32],A[32],B[32],sa[32],sb[32];
 memset(a,0,32);a[0]=0x11;memset(b,0,32);b[0]=0x22;
 x25519_base(A,a);x25519_base(B,b);x25519(sa,a,B);x25519(sb,b,A);
 printf("xagree %d\n",memcmp(sa,sb,32)==0);
 return 0;
}''')
exe = os.path.join(HERE,'t_crypto_all.exe')
cmd = [CC,'-DCRYPTO_HOST_TEST','-I'+os.path.join(ROOT,'include'),test]+srcs+['-o',exe]
r = subprocess.run(cmd, capture_output=True, text=True)
if r.returncode: print('COMPILE FAIL', r.stderr[:500]); sys.exit(1)
out = subprocess.check_output([exe], text=True)
got = {}
for line in out.splitlines():
    p = line.split(None,1)
    if len(p)==2: got[p[0]] = p[1]

def chk(name, gotv, expv):
    ok = gotv == expv
    print(('PASS' if ok else 'FAIL'), name)
    if not ok: print('  got', gotv, '\n  exp', expv)
    return ok

allok = True
allok &= chk('sha256', got.get('sha256'), hashlib.sha256(b'abc').hexdigest())
allok &= chk('hmac', got.get('hmac'), hmac.new(b'key',b'The quick brown fox jumps over the lazy dog',hashlib.sha256).hexdigest())
ikm=bytes([0x0b]*22);salt=bytes(range(13));info=bytes(range(0xf0,0xfa))
prk=hmac.new(salt,ikm,hashlib.sha256).digest()
allok &= chk('hkdf-extract', got.get('prk'), prk.hex())
okm=b'';t=b'';i=1
while len(okm)<42: t=hmac.new(prk,t+info+bytes([i]),hashlib.sha256).digest();okm+=t;i+=1
allok &= chk('hkdf-expand', got.get('okm'), okm[:42].hex())
exp_cipher='d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b3692ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc3ff4def08e4b7a9de576d26586cec64b6116'
allok &= chk('chacha20 cipher', got.get('cipher'), exp_cipher)
allok &= chk('poly1305 tag', got.get('tag'), 'd9a91881af5f6b1c1c2af62854b0e6e0')
allok &= chk('chacha decrypt', got.get('decok'), '1')
allok &= chk('x25519 base', got.get('x25519'), '2fe57da347cd62431528daac5fbb290730fff684afc4cfc2ed90995f58cb3b74')
allok &= chk('x25519 agree', got.get('xagree'), '1')
print('CRYPTO', 'ALL PASS' if allok else 'FAILED')
sys.exit(0 if allok else 1)
