/* http.c - HTTP/1.1 response helpers (T4).
 * Minimal, freestanding; host-testable with -DCRYPTO_HOST_TEST.
 */
#include "http.h"

#ifndef CRYPTO_HOST_TEST
static void *cmemchr(const void *s, int c, uint32_t n) {
    const uint8_t *p=(const uint8_t*)s;
    for (uint32_t i=0;i<n;i++) if (p[i]==(uint8_t)c) return (void*)(p+i);
    return 0;
}
static uint32_t clen(const char *s){uint32_t n=0;while(s[n])n++;return n;}
static int cstrncmp(const char *a,const char *b,uint32_t n){
    for(uint32_t i=0;i<n;i++){char x=a[i],y=b[i];
        if(x>='A'&&x<='Z')x+=32; if(y>='A'&&y<='Z')y+=32;
        if(x!=y)return x-y; if(!x)return 0;} return 0;
}
#else
#include <string.h>
#define cmemchr memchr
#define clen strlen
static int cstrncmp(const char *a,const char *b,uint32_t n){
    for(uint32_t i=0;i<n;i++){char x=a[i],y=b[i];
        if(x>='A'&&x<='Z')x+=32; if(y>='A'&&y<='Z')y+=32;
        if(x!=y)return x-y; if(!x)return 0;} return 0;
}
#endif

int http_status(const uint8_t *resp, int len) {
    if (!resp || len < 12) return -1;
    /* status line starts with "HTTP/1.x <code>" */
    if (resp[0]!='H'||resp[1]!='T'||resp[2]!='T'||resp[3]!='P'||resp[4]!='/') return -1;
    int p=5;
    while (p<len && resp[p]!=' ') p++;
    if (p+3>=len || resp[p]!=' ') return -1;
    p++;
    if (resp[p]<'0'||resp[p]>'9'||resp[p+1]<'0'||resp[p+1]>'9'||resp[p+2]<'0'||resp[p+2]>'9') return -1;
    return (resp[p]-'0')*100+(resp[p+1]-'0')*10+(resp[p+2]-'0');
}

int http_body_offset(const uint8_t *resp, int len) {
    if (!resp) return -1;
    for (int i=0;i+3<len;i++) {
        if (resp[i]=='\r'&&resp[i+1]=='\n'&&resp[i+2]=='\r'&&resp[i+3]=='\n') return i+4;
        if (resp[i]=='\n'&&resp[i+1]=='\n') return i+2;
    }
    return -1;
}

const uint8_t *http_header(const uint8_t *resp, int len, const char *name, int *vlen) {
    if (!resp||!name) return 0;
    int bo=http_body_offset(resp,len);
    if (bo<0) bo=len;
    int nlen=(int)clen(name);
    int line=0;
    while (line<bo) {
        int e=line;
        while (e<bo && resp[e]!='\n') e++;
        int lend=e-line;
        if (lend>0 && resp[line+lend-1]=='\r') lend--;
        if (lend>=nlen+1 && cstrncmp((const char*)resp+line,name,nlen)==0 && resp[line+nlen]==':') {
            int vs=line+nlen+1;
            while (vs<line+lend && (resp[vs]==' '||resp[vs]=='\t')) vs++;
            if (vlen) *vlen=line+lend-vs;
            return resp+vs;
        }
        line=e+1;
    }
    return 0;
}

/* parse a hex chunk size; returns value, advances *p past the number */
static int parse_hex(const uint8_t *s, int len, int *p) {
    int v=0;
    while (*p<len) {
        uint8_t c=s[*p];
        int d;
        if (c>='0'&&c<='9') d=c-'0';
        else if (c>='a'&&c<='f') d=c-'a'+10;
        else if (c>='A'&&c<='F') d=c-'A'+10;
        else break;
        v=v*16+d; (*p)++;
    }
    return v;
}

int http_decode_body(const uint8_t *resp, int len, uint8_t *out, int outmax) {
    int bo=http_body_offset(resp,len);
    if (bo<0) return -1;
    int vl=0;
    const uint8_t *te=http_header(resp,len,"Transfer-Encoding",&vl);
    int chunked=0;
    if (te && vl>=7) {
        /* case-insensitive "chunked" */
        static const char kw[]="chunked";
        if (cstrncmp((const char*)te,kw,7)==0) chunked=1;
    }
    const uint8_t *body=resp+bo;
    int blen=len-bo;
    if (!chunked) {
        if (blen>outmax) return -1;
        for (int i=0;i<blen;i++) out[i]=body[i];
        return blen;
    }
    /* de-chunk: <hexsize>\r\n<data>\r\n ... 0\r\n... */
    int p=0, o=0;
    while (p<blen) {
        /* skip leading CRLF */
        if (body[p]=='\r'&&p+1<blen&&body[p+1]=='\n') { p+=2; continue; }
        int sz=parse_hex(body,blen,&p);
        if (sz==0) break;
        while (p<blen && body[p]!='\n') p++;   /* consume rest of size line */
        if (p<blen) p++;
        if (sz<0 || o+sz>outmax || p+sz>blen) return -1;
        for (int i=0;i<sz;i++) out[o++]=body[p+i];
        p+=sz;
        /* consume trailing CRLF */
        if (p<blen&&body[p]=='\r') p++;
        if (p<blen&&body[p]=='\n') p++;
    }
    return o;
}

int http_redirect_path(const uint8_t *resp, int len, char *out, int outmax) {
    int vl=0;
    const uint8_t *loc=http_header(resp,len,"Location",&vl);
    if (!loc || vl<=0) return -1;
    int st=http_status(resp,len);
    if (st<300||st>=400) return -1;
    /* absolute URL: skip scheme://host, keep path */
    int p=0;
    if (vl>=7 && loc[0]=='h'&&loc[1]=='t'&&loc[2]=='t'&&loc[3]=='p') {
        int q=0;
        while (q<vl && loc[q]!=':') q++;
        q++; if (q<vl&&loc[q]=='/')q++; if (q<vl&&loc[q]=='/')q++;
        while (q<vl && loc[q]!='/') q++;
        p=q;
    }
    /* relative path: ensure leading slash */
    int o=0;
    if (p>=vl || loc[p]!='/') { if (o<outmax-1) out[o++]='/'; }
    while (p<vl && o<outmax-1) out[o++]=loc[p++];
    out[o]=0;
    return 0;
}
