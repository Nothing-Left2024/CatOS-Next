/* x509.c - Minimal X.509 DER certificate parser (T0b).
 * Extracts RSA public key (n,e), validity epochs, subject CN, TBS hash, and
 * signature.  Full chain/SAN validation is T5.
 */
#include "crypto.h"

#ifdef CRYPTO_HOST_TEST
#include <string.h>
#define cmemcpy memcpy
#define cmemset memset
#define cmemcmp memcmp
#else
static void cmemcpy(void *d, const void *s, uint32_t n) {
    uint8_t *dd=(uint8_t*)d; const uint8_t *ss=(const uint8_t*)s;
    for (uint32_t i=0;i<n;i++) dd[i]=ss[i];
}
static void cmemset(void *d,int v,uint32_t n){uint8_t*dd=(uint8_t*)d;for(uint32_t i=0;i<n;i++)dd[i]=(uint8_t)v;}
static int cmemcmp(const void*a,const void*b,uint32_t n){const uint8_t*x=a,*y=b;for(uint32_t i=0;i<n;i++)if(x[i]!=y[i])return x[i]-y[i];return 0;}
#endif

/* days from civil (Hinnant), independent of rtc.c */
static long days_civil(int y, unsigned m, unsigned d) {
    y -= m<=2;
    long era=(y>=0?y:y-399)/400;
    unsigned yoe=(unsigned)(y-era*400);
    unsigned doy=(153*(m+(m>2?-3:9))+2)/5+d-1;
    unsigned doe=yoe*365+yoe/4-yoe/100+doy;
    return era*146097+(long)doe-719468;
}
static int d2i(const uint8_t *p){return (p[0]-'0')*10+(p[1]-'0');}

/* Parse DER Time -> Unix epoch. */
static uint32_t der_time_epoch(const uint8_t *v, int len) {
    int y,mo,da,h,mi,se;
    if (len==13 && v[12]=='Z') {           /* YYMMDDHHMMSSZ */
        y=d2i(v); y += (y>=50)?1900:2000;
        mo=d2i(v+2);da=d2i(v+4);h=d2i(v+6);mi=d2i(v+8);se=d2i(v+10);
    } else if (len==15 && v[14]=='Z') {    /* YYYYMMDDHHMMSSZ */
        y=(v[0]-'0')*1000+(v[1]-'0')*100+(v[2]-'0')*10+(v[3]-'0');
        mo=d2i(v+4);da=d2i(v+6);h=d2i(v+8);mi=d2i(v+10);se=d2i(v+12);
    } else return 0;
    return (uint32_t)(days_civil(y,mo,da)*86400L+h*3600+mi*60+se);
}

/* Find the CN in an X.509 Name (SEQUENCE of SET of ATV).  Best-effort. */
static void extract_cn(const uint8_t *name, int len, char *out, int max) {
    out[0]=0;
    /* 'name' is the content of the subject SEQUENCE: a series of SET (0x31). */
    der_t rdnseq={name,len};
    /* Name ::= SEQUENCE OF RelativeDistinguishedName (SET OF AttributeTypeAndValue) */
    while (rdnseq.len>0) {
        int t2; const uint8_t *setval; int setlen;
        if (der_tlv(&rdnseq,&t2,&setval,&setlen)<0 || t2!=0x31) { continue; }
        der_t setd={setval,setlen};
        while (setd.len>0) {
            int t3; const uint8_t *atvval; int atvlen;
            if (der_tlv(&setd,&t3,&atvval,&atvlen)<0 || t3!=0x30) break;
            der_t atv={atvval,atvlen};
            int t4; const uint8_t *oid; int ol;
            if (der_tlv(&atv,&t4,&oid,&ol)<0 || t4!=0x06) continue;
            /* CN OID 2.5.4.3 = 55 04 03 */
            if (ol==3 && oid[0]==0x55 && oid[1]==0x04 && oid[2]==0x03) {
                int t5; const uint8_t *str; int sl;
                if (der_tlv(&atv,&t5,&str,&sl)>=0) {
                    int n=sl<max-1?sl:max-1;
                    cmemcpy(out,str,n); out[n]=0;
                }
                return;
            }
        }
    }
}

/* Parse subjectPublicKeyInfo: RSA n (INTEGER) and e (INTEGER). */
static int parse_spki(const uint8_t *spki, int len, x509_cert_t *out) {
    der_t d={spki,len};
    int tag;const uint8_t *val;int vlen;
    if (der_tlv(&d,&tag,&val,&vlen)<0 || tag!=0x30) return -1;
    der_t alg={val,vlen};
    int t;const uint8_t *oid;int ol;
    if (der_tlv(&alg,&t,&oid,&ol)<0 || t!=0x06) return -1;
    /* rsaEncryption OID 1.2.840.113549.1.1.1 = 2a 86 48 86 f7 0d 01 01 01 */
    static const uint8_t rsa_oid[]={0x2a,0x86,0x48,0x86,0xf7,0x0d,0x01,0x01,0x01};
    if (ol!=9 || cmemcmp(oid,rsa_oid,9)) return -1;
    /* BIT STRING holding RSAPublicKey SEQUENCE */
    der_t bs={d.p,d.len};
    if (der_tlv(&bs,&t,&val,&vlen)<0 || t!=0x03 || vlen<1) return -1;
    const uint8_t *rk=val+1; int rklen=vlen-1;   /* skip unused-bits byte */
    der_t r={rk,rklen};
    if (der_tlv(&r,&t,&val,&vlen)<0 || t!=0x30) return -1;
    der_t nums={val,vlen};
    const uint8_t *nv,*ev;int nl,el;
    if (der_tlv(&nums,&t,&nv,&nl)<0 || t!=0x02) return -1;
    if (der_tlv(&nums,&t,&ev,&el)<0 || t!=0x02) return -1;
    if (nl>0 && nv[0]==0) {nv++;nl--;}   /* strip DER leading zero BEFORE size check */
    if (nl>(int)sizeof(out->n)) return -1;
    cmemcpy(out->n,nv,nl);out->nlen=nl;
    uint32_t e=0;for(int i=0;i<el;i++)e=(e<<8)|ev[i];
    out->e=e;
    return 0;
}

/* Parse SAN dNSName entries from an extensions [3] block into cert->san. */
static void parse_san(const uint8_t *ext, int len, x509_cert_t *out) {
    der_t d={ext,len};
    int tag;const uint8_t *val;int vlen;
    if (der_tlv(&d,&tag,&val,&vlen)<0 || tag!=0xa3) return;  /* [3] EXPLICIT */
    der_t exts={val,vlen};
    if (der_tlv(&exts,&tag,&val,&vlen)<0 || tag!=0x30) return; /* SEQUENCE OF Extension */
    der_t el={val,vlen};
    static const uint8_t san_oid[]={0x55,0x1d,0x11};
    while (el.len>0 && out->san_count<4) {
        int t;const uint8_t *ev;int evlen;
        if (der_tlv(&el,&t,&ev,&evlen)<0 || t!=0x30) break;
        der_t e={ev,evlen};
        int t2;const uint8_t *oid;int ol;
        if (der_tlv(&e,&t2,&oid,&ol)<0 || t2!=0x06) continue;
        if (ol!=3 || cmemcmp(oid,san_oid,3)) continue;
        /* skip optional critical BOOLEAN (peek on a copy!) */
        { der_t ep=e;
          if (der_tlv(&ep,&t2,0,0)>=0 && t2==0x01) e=ep; }
        /* extnValue OCTET STRING -> GeneralNames SEQUENCE */
        if (der_tlv(&e,&t2,&ev,&evlen)<0 || t2!=0x04) continue;
        der_t gn={ev,evlen};
        if (der_tlv(&gn,&t2,&ev,&evlen)<0 || t2!=0x30) continue;
        der_t names={ev,evlen};
        while (names.len>0 && out->san_count<4) {
            int t3;const uint8_t *dns;int dl;
            if (der_tlv(&names,&t3,&dns,&dl)<0) break;
            if (t3==0x82 && dl>0 && dl<64) {   /* [2] dNSName (IA5String) */
                int k=out->san_count;
                for (int i=0;i<dl;i++) out->san[k][i]=(char)dns[i];
                out->san[k][dl]=0; out->san_count++;
            }
        }
    }
}

int x509_parse(const uint8_t *der, uint32_t derlen, x509_cert_t *out) {
    cmemset(out,0,sizeof(*out));
    der_t top={der,(int)derlen};
    int tag;const uint8_t *cert;int certlen;
    if (der_tlv(&top,&tag,&cert,&certlen)<0 || tag!=0x30) return -1;
    der_t c={cert,certlen};
    int t;const uint8_t *tbs;int tbslen;
    if (der_tlv(&c,&t,&tbs,&tbslen)<0 || t!=0x30) return -1;
    /* TBS hash = SHA-256 of full TBS TLV (from tbs-2 header bytes approx) */
    /* find header length by re-deriving: TBS content starts at tbs; the TLV
     * header is between cert start and tbs.  Use standard: hash from tag byte. */
    const uint8_t *tbs_start = cert;               /* points at TBS tag */
    sha256(tbs_start, (uint32_t)(c.p - tbs_start), out->tbs_hash);

    der_t tb={tbs,tbslen};
    /* optional [0] version */
    if (der_tlv(&tb,&t,0,0)>=0 && t==0xa0) { /* consumed */ }
    else { /* no version: put back by re-init excluding? restart */ }
    /* serialNumber */
    if (der_tlv(&tb,&t,0,0)<0 || t!=0x02) return -1;
    /* signature alg */
    if (der_tlv(&tb,&t,0,0)<0 || t!=0x30) return -1;
    /* issuer */
    if (der_tlv(&tb,&t,0,0)<0 || t!=0x30) return -1;
    /* validity */
    const uint8_t *val;int vlen;
    if (der_tlv(&tb,&t,&val,&vlen)<0 || t!=0x30) return -1;
    der_t vt={val,vlen};
    const uint8_t *tv;int tl;
    if (der_tlv(&vt,&t,&tv,&tl)<0) return -1;
    out->not_before=der_time_epoch(tv,tl);
    if (der_tlv(&vt,&t,&tv,&tl)<0) return -1;
    out->not_after=der_time_epoch(tv,tl);
    /* subject */
    const uint8_t *subj;int subjlen;
    if (der_tlv(&tb,&t,&subj,&subjlen)<0 || t!=0x30) return -1;
#ifdef X509_DEBUG
    { extern int printf(const char*,...); printf("subject len=%d first=%02x %02x\n",subjlen,subj[0],subj[1]); }
#endif
    extract_cn(subj,subjlen,out->cn,sizeof(out->cn));
    /* SPKI */
    const uint8_t *spki;int spkilen;
    if (der_tlv(&tb,&t,&spki,&spkilen)<0 || t!=0x30) return -1;
    if (parse_spki(spki,spkilen,out)<0) return -1;
    /* optional extensions [3] in TBS carry SAN dNSName */
    {
        const uint8_t *extv;int extlen;
        while (tb.len>0) {
            const uint8_t *start=tb.p; int rem=tb.len;
            if (der_tlv(&tb,&t,&extv,&extlen)<0) break;
            if (t==0xa3) { parse_san(start, rem, out); break; }
        }
    }
    /* skip remaining extensions; get signatureAlgorithm + signatureValue */
    while (c.len>0) { der_tlv(&c,&t,&val,&vlen); if (t==0x30) break; }
    if (t!=0x30) return -1;                 /* signatureAlgorithm */
    out->sig_alg_sha256=1;                  /* assume sha256WithRSA */
    if (der_tlv(&c,&t,&val,&vlen)<0 || t!=0x03 || vlen<1) return -1;
    const uint8_t *sv=val+1;int svlen=vlen-1;
    if (svlen>0 && sv[0]==0) {sv++;svlen--;}   /* strip DER leading zero */
    if (svlen>(int)sizeof(out->sig)) return -1;
    cmemcpy(out->sig,sv,svlen);out->siglen=svlen;
    return 0;
}

/* case-insensitive ASCII lowercase compare */
static int ci_eq(const char *a, const char *b) {
    while (*a && *b) {
        char x=*a++, y=*b++;
        if (x>='A'&&x<='Z') x+=32;
        if (y>='A'&&y<='Z') y+=32;
        if (x!=y) return 0;
    }
    return *a==*b;
}
/* match one SAN/CN pattern against host (supports leftmost '*' wildcard) */
static int host_match(const char *pat, const char *host) {
    if (!pat[0]||!host[0]) return 0;
    if (pat[0]=='*' && pat[1]=='.') {
        const char *dot=host;
        while (*dot && *dot!='.') dot++;   /* wildcard matches exactly one label */
        if (!*dot) return 0;
        return ci_eq(pat+1, dot);
    }
    return ci_eq(pat, host);
}
int x509_verify_host(const x509_cert_t *c, const char *host) {
    if (!c||!host||!host[0]) return -1;
    /* strip trailing dot from host */
    char h[128]; int hl=0;
    while (host[hl] && hl<127) { h[hl]=host[hl]; hl++; }
    h[hl]=0;
    if (hl>0 && h[hl-1]=='.') h[--hl]=0;
    /* prefer SAN dNSName; fall back to CN when no SAN present */
    if (c->san_count>0) {
        for (int i=0;i<c->san_count;i++)
            if (host_match(c->san[i],h)) return 0;
        return -1;
    }
    return (c->cn[0] && host_match(c->cn,h)) ? 0 : -1;
}
int x509_check_validity(const x509_cert_t *c, uint32_t now) {
    if (!c || c->not_before==0 || c->not_after==0) return -1;
    if (now < c->not_before || now > c->not_after) return -1;
    return 0;
}
