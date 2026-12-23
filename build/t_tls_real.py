#!/usr/bin/env python3
"""End-to-end TLS 1.3 acceptance test against REAL OpenSSL s_server.

Unlike t_tls_mock.py (which uses a Python mock built from the same assumptions
as the C code), this drives the actual kernel TLS/crypto sources over a real
TCP socket to `openssl s_server -tls1_3`.  Any deviation from RFC 8446 that
the mock tolerated will show up here.

The C harness is embedded here so this single .py is self-contained.
"""
import os, sys, time, socket, subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
EXE = os.path.join(HERE, "t_tls_real.exe")
CERT = os.path.join(HERE, "_tls_real_cert.pem")
KEY = os.path.join(HERE, "_tls_real_key.pem")
HOST = "localhost"

C_SRC = r"""
#include "tls.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#define closesocket close
#define INVALID_SOCKET (-1)
#define SOCKET int
#endif
extern long time(long *tloc);
unsigned int rtc_epoch(void){return (unsigned int)time(0);}
unsigned int proc_ticks(void){static unsigned int t=0;return t++;}

static SOCKET g_sock = (SOCKET)-1;
static int tsend(void*ud,const uint8_t*b,int len){
    (void)ud; int s=0;
    while(s<len){int n=send(g_sock,(const char*)b+s,len-s,0); if(n<=0)return -1; s+=n;}
    return len;
}
static int trecv(void*ud,uint8_t*b,int max){
    (void)ud; int n=recv(g_sock,(char*)b,max,0);
    if(n<=0)return -1;   /* closed or error -> fail fast */
    return n;
}
static uint32_t tnow(void*ud){(void)ud;static uint32_t t=0;return (t+=100);}

int main(int argc,char**argv){
    int port = argc>1?atoi(argv[1]):14433;
    const char*host = argc>2?argv[2]:"localhost";
#ifdef _WIN32
    WSADATA wsa; if(WSAStartup(MAKEWORD(2,2),&wsa)){fprintf(stderr,"WSA_FAIL\n");return 9;}
#endif
    g_sock=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    struct sockaddr_in sa; memset(&sa,0,sizeof(sa));
    sa.sin_family=AF_INET; sa.sin_port=htons((unsigned short)port);
    inet_pton(AF_INET,"127.0.0.1",&sa.sin_addr);
    if(connect(g_sock,(struct sockaddr*)&sa,sizeof(sa))<0){fprintf(stderr,"CONNECT_FAIL\n");return 8;}
    tls_io_t io={tsend,trecv,tnow,0};
    tls_keys_t keys; x509_cert_t cert; memset(&keys,0,sizeof(keys)); memset(&cert,0,sizeof(cert));
    int r=tls_handshake(&io,host,&keys,&cert);
    fprintf(stderr,"HANDSHAKE=%d established=%d cn=%s\n",r,keys.established,cert.cn);
    if(r!=TLS_OK){closesocket(g_sock);return 1;}
    const char *req="GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    static uint8_t frec[2048];
    int fn=tls_seal_record(&keys,0,(const uint8_t*)req,(uint32_t)strlen(req),23,frec,sizeof(frec));
    if(fn<0||tsend(0,frec,fn)<0){fprintf(stderr,"SEND_FAIL\n");return 2;}
    static uint8_t rbuf[16384];
    int total=0;
    for(int k=0;k<12;k++){
        int it=0;
        int rn=tls_recv_record(&io,&keys,1,rbuf,sizeof(rbuf),&it);
        fprintf(stderr,"RECV=%d inner_type=%d\n",rn,it);
        if(rn<=0)break;
        if(it==21)break;
        if(it!=23)continue;   /* NewSessionTicket (22) etc: not HTTP body */
        int take=rn; if(total+take>1000)take=1000-total;
        fwrite(rbuf,1,take,stderr);
        total+=take;
        if(total>=1000)break;
    }
    closesocket(g_sock);
    return total>0?0:3;
}
"""


def build_harness():
    csrc = os.path.join(HERE, "t_tls_real.c")
    open(csrc, "w", encoding="utf-8").write(C_SRC)
    cc = os.environ.get("CC", "gcc")
    cryptos = [os.path.join(ROOT, "src", "crypto", x + ".c") for x in
               ("sha256", "hmac_hkdf", "chacha20", "rng", "x25519",
                "bignum", "rsa", "base64", "asn1", "x509")]
    cmd = [cc, "-DCRYPTO_HOST_TEST", "-I" + os.path.join(ROOT, "include"),
           csrc] + cryptos + [os.path.join(ROOT, "src", "tls.c"), "-o", EXE]
    if os.name == "nt":
        cmd.append("-lws2_32")
    else:
        cmd.append("-lcrypto")
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0:
        raise RuntimeError("harness compile failed:\n" + r.stderr.decode(errors="replace"))


def make_cert():
    cmd = ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
           "-keyout", KEY, "-out", CERT, "-days", "30",
           "-subj", "/CN=localhost",
           "-addext", "subjectAltName=DNS:localhost"]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0:
        raise RuntimeError("openssl req failed:\n" + r.stderr.decode(errors="replace"))


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def main():
    build_harness()
    if not os.path.exists(CERT) or not os.path.exists(KEY):
        make_cert()
    port = free_port()
    keylog = os.path.join(HERE, "_tls_real_keylog.txt")
    try:
        os.remove(keylog)
    except OSError:
        pass
    srv = subprocess.Popen(
        ["openssl", "s_server", "-tls1_3", "-accept", str(port),
         "-cert", CERT, "-key", KEY, "-www", "-state", "-keylogfile", keylog],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        # wait until port accepts
        for _ in range(50):
            try:
                c = socket.create_connection(("127.0.0.1", port), 0.1)
                c.close()
                break
            except OSError:
                time.sleep(0.05)
        r = subprocess.run([EXE, str(port), HOST],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=30)
        print("=== client ===")
        print(r.stderr.decode(errors="replace"))
        if os.path.exists(keylog):
            print("=== openssl keylog ===")
            print(open(keylog).read())
        time.sleep(0.2)
        return r.returncode
    finally:
        srv.terminate()
        try:
            srv.wait(timeout=2)
        except subprocess.TimeoutExpired:
            srv.kill()
        try:
            serr = srv.stderr.read(8192).decode(errors="replace")
        except Exception:
            serr = ""
        if serr:
            print("=== openssl s_server ===")
            print(serr[:4000])


if __name__ == "__main__":
    sys.exit(main())
