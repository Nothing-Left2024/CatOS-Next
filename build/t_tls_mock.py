#!/usr/bin/env python3
"""Minimal TLS 1.3 mock server for CatOS tls_handshake() acceptance test.
Speaks the C test program's framed I/O over stdin/stdout (4-byte BE length).
Implements RFC 8446 key schedule + ChaCha20-Poly1305 records with cryptography.
"""
import os, sys, struct, hashlib, hmac, subprocess, datetime
from cryptography.hazmat.primitives.asymmetric import x25519, rsa, padding
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography import x509 as cx509
from cryptography.x509.oid import NameOID

EXE = os.path.join(os.path.dirname(__file__), "t_tls_io.exe")

# The C side of the framed-I/O handshake harness is embedded here so this
# single .py is self-contained and reproducible (build/*.c is gitignored).
C_IO_SRC = r"""
#include "tls.h"
#include <stdio.h>
#include <string.h>
/* host CRT time() - avoid <time.h> shadowed by kernel include/time.h */
extern long time(long *tloc);
#ifdef _WIN32
extern int _setmode(int fd, int mode);
#define BIN_MODE 0x8000
#endif
unsigned int rtc_epoch(void){return (unsigned int)time(0);}
unsigned int proc_ticks(void){static unsigned int t=0;return t++;}
static int tsend(void*ud,const uint8_t*b,int len){
    (void)ud;
    uint8_t h[4]={(uint8_t)(len>>24),(uint8_t)(len>>16),(uint8_t)(len>>8),(uint8_t)len};
    fwrite(h,1,4,stdout);fwrite(b,1,len,stdout);fflush(stdout);return len;
}
static uint8_t rxbuf[65536];
static int rxpos=0,rxlen=0;
static int trecv(void*ud,uint8_t*b,int max){
    (void)ud;
    if(rxpos>=rxlen){
        uint8_t h[4];
        if(fread(h,1,4,stdin)!=4)return 0;
        int len=(h[0]<<24)|(h[1]<<16)|(h[2]<<8)|h[3];
        if(len<=0||len>(int)sizeof(rxbuf))return -1;
        if(fread(rxbuf,1,len,stdin)!=(size_t)len)return -1;
        rxpos=0;rxlen=len;
    }
    int n=rxlen-rxpos; if(n>max)n=max;
    memcpy(b,rxbuf+rxpos,n);rxpos+=n;
    return n;
}
static uint32_t tnow(void*ud){(void)ud;static uint32_t t=0;return (t+=100);}
int main(void){
#ifdef _WIN32
    _setmode(0,BIN_MODE); _setmode(1,BIN_MODE);
#endif
    tls_io_t io={tsend,trecv,tnow,0};
    tls_keys_t keys;x509_cert_t cert;
    int r=tls_handshake(&io,"localhost",&keys,&cert);
    fprintf(stderr,"RESULT=%d established=%d\n",r,keys.established);
    if(r==0)fprintf(stderr,"CN=%s\n",cert.cn);
    return r==0?0:1;
}
"""

def build_harness():
    here=os.path.dirname(os.path.abspath(__file__))
    root=os.path.dirname(here)
    csrc=os.path.join(here,"t_tls_io.c")
    open(csrc,"w",encoding="utf-8").write(C_IO_SRC)
    cc=os.environ.get("CC","gcc")
    cryptos=[os.path.join(root,"src","crypto",x+".c") for x in
             ("sha256","hmac_hkdf","chacha20","rng","x25519","bignum","rsa","base64","asn1","x509")]
    cmd=[cc,"-DCRYPTO_HOST_TEST","-I"+os.path.join(root,"include"),
         csrc]+cryptos+[os.path.join(root,"src","tls.c"),"-o",EXE]
    r=subprocess.run(cmd,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    if r.returncode!=0:
        raise RuntimeError("harness compile failed:/n"+r.stderr.decode(errors="replace"))



def Hx(salt, ikm): return hmac.new(salt, ikm, hashlib.sha256).digest()
def HE(prk, info, L):
    out=b""; t=b""; i=1
    while len(out)<L:
        t=hmac.new(prk,t+info+bytes([i]),hashlib.sha256).digest(); out+=t; i+=1
    return out[:L]
def EL(secret,label,ctx,L):
    lab=b"tls13 "+label
    return HE(secret,bytes([L>>8,L&255,len(lab)])+lab+bytes([len(ctx)])+ctx,L)
def Derive(secret,label,ctx): return EL(secret,label,ctx,32)
def hsmsg(t,body): return bytes([t])+len(body).to_bytes(3,"big")+body
def record(ct,inner):
    # ct: 22 handshake, 23 app; inner includes type byte appended by caller
    return bytes([23,3,3])+len(inner).to_bytes(2,"big")+inner

def make_cert():
    k=rsa.generate_private_key(public_exponent=65537,key_size=2048)
    n=(datetime.datetime.now(datetime.timezone.utc)-datetime.timedelta(days=1))
    c=(cx509.CertificateBuilder().subject_name(cx509.Name([cx509.NameAttribute(NameOID.COMMON_NAME,"localhost")]))
       .issuer_name(cx509.Name([cx509.NameAttribute(NameOID.COMMON_NAME,"localhost")]))
       .public_key(k.public_key()).serial_number(1).not_valid_before(n)
       .not_valid_after(n+datetime.timedelta(days=30)).sign(k,hashes.SHA256()))
    return k,c.public_bytes(serialization.Encoding.DER)

def parse_exts(body):
    exts={};p=0
    while p+4<=len(body):
        t=int.from_bytes(body[p:p+2],"big");l=int.from_bytes(body[p+2:p+4],"big");p+=4
        exts[t]=body[p:p+l];p+=l
    return exts
def ext(t,data): return t.to_bytes(2,"big")+len(data).to_bytes(2,"big")+data

def read_frame(p):
    h=p.stdout.read(4)
    if len(h)<4: raise EOFError
    n=int.from_bytes(h,"big")
    d=p.stdout.read(n)
    if len(d)<n: raise EOFError
    return d
def write_frame(p,d):
    p.stdin.write(len(d).to_bytes(4,"big")+d);p.stdin.flush()

def seal(key,iv,seq,plain,inner_type):
    nonce=bytearray(iv)
    for i in range(8):nonce[11-i]^=(seq>>(8*i))&255
    aad=bytes([23,3,3])+len(plain+bytes([inner_type])+b"\x00"*0+bytes(16)).to_bytes(2,"big")
    # AEAD len = plaintext+inner_type+16
    alen=len(plain)+1+16
    aad=bytes([23,3,3])+alen.to_bytes(2,"big")
    ct=ChaCha20Poly1305(key).encrypt(bytes(nonce),plain+bytes([inner_type]),aad)
    return bytes([23,3,3])+alen.to_bytes(2,"big")+ct

def main():
    build_harness()
    rsa_key,cert_der=make_cert()
    srv=x25519.X25519PrivateKey.generate()
    p=subprocess.Popen([EXE],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    try:
        ch=read_frame(p)                     # ClientHello record
        assert ch[0]==22
        chmsg=ch[5:]
        chbody=chmsg[4:]
        exts=parse_exts(chbody[43:])  # skip version/random/sid/ciphers/comp/extlen
        cli_pub=exts[0x33][6:38]
        shared=srv.exchange(x25519.X25519PublicKey.from_public_bytes(cli_pub))
        # ServerHello
        shbody=bytes([3,3])+os.urandom(32)+bytes([0])+bytes.fromhex("1303")+bytes([0])
        shks=ext(0x33,bytes.fromhex("001d0020")+srv.public_key().public_bytes(serialization.Encoding.Raw,serialization.PublicFormat.Raw))
        shbody+= (len(ext(0x2b,b"\x02\x03\x04")+shks)).to_bytes(2,"big")
        shbody+= ext(0x2b,b"\x02\x03\x04")+shks
        sh=hsmsg(2,shbody)
        transcript=chmsg+sh
        th=hashlib.sha256(transcript).digest()
        # key schedule
        Z=bytes(32)
        early=Hx(Z,Z);derived=Derive(early,b"derived",hashlib.sha256(b"").digest())
        hssec=Hx(derived,shared)
        c_hs=Derive(hssec,b"c hs traffic",th);s_hs=Derive(hssec,b"s hs traffic",th)
        c_hs_key=EL(c_hs,b"key",b"",32);s_hs_key=EL(s_hs,b"key",b"",32)
        c_hs_iv=EL(c_hs,b"iv",b"",12);s_hs_iv=EL(s_hs,b"iv",b"",12)
        hs_derived=Derive(hssec,b"derived",hashlib.sha256(b"").digest())
        master=Hx(hs_derived,Z)
        # encrypted handshake messages: EE, Certificate, CertVerify, Finished
        ee=hsmsg(8,b"")
        cert_entry=len(cert_der).to_bytes(3,"big")+cert_der+b"\x00\x00"
        certmsg=hsmsg(11,b"\x00"+len(cert_entry).to_bytes(3,"big")+cert_entry)
        # transcript for CV = ch+sh+EE+Cert
        t_cv=hashlib.sha256(transcript+ee+certmsg).digest()
        sig=rsa_key.sign(b"\x20"*64+b"TLS 1.3, server CertificateVerify\x00"+t_cv,
                         padding.PSS(mgf=padding.MGF1(hashes.SHA256()),salt_length=32),
                         hashes.SHA256())
        cv=hsmsg(15,bytes.fromhex("0804")+len(sig).to_bytes(2,"big")+sig)
        t_fin=hashlib.sha256(transcript+ee+certmsg+cv).digest()
        # RFC 8446 4.4.4: finished_key = HKDF-Expand-Label(s_hs traffic secret,
        # "finished", "", 32) -- NOT the s_hs AEAD key.
        finkey=EL(s_hs,b"finished",b"",32)
        verify=hmac.new(finkey,t_fin,hashlib.sha256).digest()
        fin=hsmsg(20,verify)
        # transcript full
        full=transcript+ee+certmsg+cv+fin
        # send ServerHello plaintext
        write_frame(p,bytes([22,3,1])+len(sh).to_bytes(2,"big")+sh)
        # RFC 8446 D.4 middlebox compatibility: plaintext ChangeCipherSpec
        write_frame(p,bytes([20,3,3,0,1,1]))
        # send encrypted handshake records (one per message, seq increments)
        seq=0
        for m in (ee,certmsg,cv,fin):
            write_frame(p,seal(s_hs_key,s_hs_iv,seq,m,22));seq+=1
        # read client Finished
        cf=read_frame(p)
        err=p.stderr.read().decode(errors="replace")
        print("client frame len",len(cf))
        ok = "RESULT=0" in err and "established=1" in err
        print("RESULT0" if ok else "RESULT_FAIL")
        return 0 if ok else 1
    except Exception as e:
        try:
            p.kill();err=p.stderr.read().decode(errors="replace")
        except Exception: err=""
        print("MOCK ERROR",repr(e),err.strip())
        print("RESULT_FAIL")
    finally:
        try:p.wait(timeout=2)
        except Exception:p.kill()

if __name__=="__main__":sys.exit(main())
