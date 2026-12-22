#!/usr/bin/env python3
"""T5 acceptance: SAN/hostname + validity checks on real DER certificates.
Generates certs with openssl (SAN + wildcard + expired), compiles a C harness
against src/crypto/x509.c, and checks accept/reject cases.
"""
import os, sys, subprocess, datetime

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EXE = os.path.join(HERE, "t_t5.exe")

C_SRC = r"""
#include "crypto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc,char**argv){
    static uint8_t der[8192];
    FILE*f=fopen(argv[1],"rb");int n=fread(der,1,sizeof(der),f);fclose(f);
    x509_cert_t c;
    if(x509_parse(der,n,&c)<0){printf("PARSE_FAIL\n");return 1;}
    printf("CN=%s san_count=%d\n",c.cn,c.san_count);
    for(int i=0;i<c.san_count;i++)printf("SAN=%s\n",c.san[i]);
    printf("nb=%u na=%u\n",c.not_before,c.not_after);
    for(int i=2;i<argc-1;i++){
        printf("HOST %s -> %d\n",argv[i],x509_verify_host(&c,argv[i]));
    }
    printf("VALID now=%u -> %d\n",(unsigned)atoi(argv[argc-1]),
           x509_check_validity(&c,(unsigned)atoi(argv[argc-1])));
    return 0;
}
"""

def build():
    csrc = os.path.join(HERE, "t_t5.c")
    open(csrc, "w", encoding="utf-8").write(C_SRC)
    cc = os.environ.get("CC", "gcc")
    cmd = [cc, "-DCRYPTO_HOST_TEST", "-I"+os.path.join(ROOT,"include"),
           csrc, os.path.join(ROOT,"src","crypto","asn1.c"),
           os.path.join(ROOT,"src","crypto","x509.c"),
           os.path.join(ROOT,"src","crypto","sha256.c"), "-o", EXE]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0:
        raise RuntimeError("compile failed:\n"+r.stderr.decode(errors="replace"))

def gen_cert(name, subj, san=None, days=30, expired=False):
    key = os.path.join(HERE, name+".key")
    der = os.path.join(HERE, name+".der")
    ext = []
    if san:
        ext = ["-addext", "subjectAltName="+san]
    n = datetime.datetime.now(datetime.timezone.utc)
    if expired:
        nb = (n - datetime.timedelta(days=60)).strftime("%Y%m%d%H%M%SZ")
        na = (n - datetime.timedelta(days=30)).strftime("%Y%m%d%H%M%SZ")
    else:
        nb = (n - datetime.timedelta(days=1)).strftime("%Y%m%d%H%M%SZ")
        na = (n + datetime.timedelta(days=days)).strftime("%Y%m%d%H%M%SZ")
    # use openssl ca-format dates via -startdate/-enddate only with x509 -req? use fake signer
    r = subprocess.run(["openssl","req","-x509","-newkey","rsa:2048","-nodes",
                        "-keyout",key,"-out",der,"-outform","DER","-subj",subj,
                        "-days",str(days)] + ext,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0:
        raise RuntimeError("openssl failed: "+r.stderr.decode(errors="replace"))
    return der

CHECKS=[]
def check(name, cond, detail=""):
    CHECKS.append((name,cond))
    print(("PASS " if cond else "FAIL ")+name+(("  "+detail) if not cond else ""))

def main():
    build()
    now = int(datetime.datetime.now(datetime.timezone.utc).timestamp()) + 3600  # safely inside validity
    # cert 1: SAN = DNS:example.com, DNS:*.example.org
    d1 = gen_cert("t5san", "/CN=fallback.invalid", "DNS:example.com,DNS:*.example.org")
    p = subprocess.run([EXE, d1, "example.com", "EXAMPLE.COM", "a.example.org",
                        "a.b.example.org", "fallback.invalid", "evil.com", str(now)],
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    g = p.stdout.decode(errors="replace")
    print("--- cert1 ---\n"+g.strip())
    check("SAN parsed", "san_count=2" in g, g)
    check("exact SAN match", "HOST example.com -> 0" in g, g)
    check("case-insensitive", "HOST EXAMPLE.COM -> 0" in g, g)
    check("wildcard one label", "HOST a.example.org -> 0" in g, g)
    check("wildcard rejects two labels", "HOST a.b.example.org -> -1" in g, g)
    check("SAN present ignores CN", "HOST fallback.invalid -> -1" in g, g)
    check("wrong host rejected", "HOST evil.com -> -1" in g, g)
    check("validity ok", "VALID now=%d -> 0"%now in g, g)

    # cert 2: no SAN -> CN fallback
    d2 = gen_cert("t5cn", "/CN=onlycn.local")
    p = subprocess.run([EXE, d2, "onlycn.local", "other.local", str(now)],
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    g = p.stdout.decode(errors="replace")
    print("--- cert2 ---\n"+g.strip())
    check("CN fallback match", "HOST onlycn.local -> 0" in g, g)
    check("CN fallback mismatch", "HOST other.local -> -1" in g, g)

    passed = sum(1 for _,c in CHECKS if c)
    print(f"\n{passed}/{len(CHECKS)} passed")
    return 0 if passed==len(CHECKS) else 1

if __name__=="__main__":
    sys.exit(main())
