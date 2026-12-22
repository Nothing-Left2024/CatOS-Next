#!/usr/bin/env python3
"""T4 HTTP/1.1 response-helper acceptance test (host).
Embeds a tiny C harness, compiles src/http.c with -DCRYPTO_HOST_TEST, feeds
several raw HTTP responses through stdin and checks the decoded results.
"""
import os, sys, subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EXE = os.path.join(HERE, "t_http.exe")

C_SRC = r"""
#include "http.h"
#include <stdio.h>
#include <string.h>
int main(void){
    static uint8_t resp[8192], out[8192];
    int n = fread(resp,1,sizeof(resp),stdin);
    int st = http_status(resp,n);
    int bo = http_body_offset(resp,n);
    int dl = http_decode_body(resp,n,out,sizeof(out));
    char redir[512];
    int rr = http_redirect_path(resp,n,redir,sizeof(redir));
    printf("status=%d bodyoff=%d declen=%d redir=%d\n",st,bo,dl,rr);
    printf("decoded=");
    for(int i=0;i<dl && i<256;i++) fputc(out[i],stdout);
    printf("\ndeclen=%d\n",dl);
    if(rr==0) printf("redirpath=%s\n",redir);
    /* header probe */
    int vl=0; const uint8_t *v=http_header(resp,n,"content-type",&vl);
    if(v){ printf("ctype="); for(int i=0;i<vl;i++) fputc(v[i],stdout); printf("\n"); }
    return 0;
}
"""

def build():
    csrc = os.path.join(HERE, "t_http.c")
    open(csrc, "w", encoding="utf-8").write(C_SRC)
    cc = os.environ.get("CC", "gcc")
    cmd = [cc, "-DCRYPTO_HOST_TEST", "-I"+os.path.join(ROOT,"include"),
           csrc, os.path.join(ROOT,"src","http.c"), "-o", EXE]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0:
        raise RuntimeError("compile failed:\n"+r.stderr.decode(errors="replace"))

def run(resp):
    p = subprocess.run([EXE], input=resp, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return p.stdout.decode(errors="replace")

CHECKS = []
def check(name, got, want):
    ok = want in got
    CHECKS.append((name, ok))
    print(("PASS " if ok else "FAIL ")+name)
    if not ok:
        print("   wanted substring:", repr(want))
        print("   got:", repr(got))

def main():
    build()
    # 1. simple identity response
    r1 = (b"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 5\r\n\r\n"
          b"hello")
    g = run(r1)
    check("status 200", g, "status=200")
    check("identity body", g, "decoded=hello")
    check("header case-insensitive", g, "ctype=text/plain")

    # 2. chunked response
    r2 = (b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
          b"5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n")
    g = run(r2)
    check("chunked status", g, "status=200")
    check("chunked decoded", g, "decoded=hello world")
    check("chunked declen", g, "declen=11")

    # 3. 302 relative redirect
    r3 = (b"HTTP/1.1 302 Found\r\nLocation: /new/path\r\nContent-Length: 0\r\n\r\n")
    g = run(r3)
    check("redirect status", g, "status=302")
    check("relative redirect", g, "redirpath=/new/path")

    # 4. 301 absolute redirect
    r4 = (b"HTTP/1.1 301 Moved\r\nLocation: http://example.com/a/b?q=1\r\n\r\n")
    g = run(r4)
    check("absolute redirect path", g, "redirpath=/a/b?q=1")

    # 5. 404 error body
    r5 = b"HTTP/1.1 404 Not Found\r\nContent-Length: 3\r\n\r\nooo"
    g = run(r5)
    check("status 404", g, "status=404")
    check("404 body", g, "decoded=ooo")

    passed = sum(1 for _,ok in CHECKS if ok)
    print(f"\n{passed}/{len(CHECKS)} passed")
    return 0 if passed==len(CHECKS) else 1

if __name__ == "__main__":
    sys.exit(main())
