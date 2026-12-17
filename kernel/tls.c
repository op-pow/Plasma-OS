/* PlasmaOS minimal TLS 1.3 client (X25519 + AES-128-GCM + SHA-256).
 * No certificate chain validation yet: the handshake is encrypted and the
 * server Finished is checked, but X.509 signatures are not verified. */

static void tls_copy(UINT8 *d, const UINT8 *s, UINT32 n)
{
    for (UINT32 i = 0; i < n; i++) d[i] = s[i];
}

static void tls_zero(UINT8 *d, UINT32 n)
{
    for (UINT32 i = 0; i < n; i++) d[i] = 0;
}

static int tls_same(const UINT8 *a, const UINT8 *b, UINT32 n)
{
    UINT8 x = 0;

    for (UINT32 i = 0; i < n; i++) x |= (UINT8)(a[i] ^ b[i]);
    return x == 0;
}

static int tls_is_https(const char *u)
{
    return u[0]=='h' && u[1]=='t' && u[2]=='t' && u[3]=='p' && u[4]=='s' && u[5]==':' &&
           u[6]=='/' && u[7]=='/';
}

/* ---------------- SHA-256 ---------------- */

typedef struct {
    UINT32 h[8];
    UINT64 len;
    UINT8 buf[64];
    UINT32 n;
} SHA256_CTX;

static const UINT32 sha_k[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

#define T_ROR(x,n) (((x)>>(n))|((x)<<(32-(n))))

static void sha_block(SHA256_CTX *c, const UINT8 *p)
{
    UINT32 w[64], a, b, d, e, f, g, h, t1, t2, cc;

    for (int i = 0; i < 16; i++) w[i] = be32(p + i * 4);
    for (int i = 16; i < 64; i++) {
        UINT32 s0 = T_ROR(w[i-15],7) ^ T_ROR(w[i-15],18) ^ (w[i-15] >> 3);
        UINT32 s1 = T_ROR(w[i-2],17) ^ T_ROR(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    a=c->h[0]; b=c->h[1]; cc=c->h[2]; d=c->h[3];
    e=c->h[4]; f=c->h[5]; g=c->h[6]; h=c->h[7];
    for (int i = 0; i < 64; i++) {
        UINT32 S1 = T_ROR(e,6) ^ T_ROR(e,11) ^ T_ROR(e,25);
        UINT32 ch = (e & f) ^ (~e & g);
        t1 = h + S1 + ch + sha_k[i] + w[i];
        UINT32 S0 = T_ROR(a,2) ^ T_ROR(a,13) ^ T_ROR(a,22);
        UINT32 maj = (a & b) ^ (a & cc) ^ (b & cc);
        t2 = S0 + maj;
        h=g; g=f; f=e; e=d+t1; d=cc; cc=b; b=a; a=t1+t2;
    }
    c->h[0]+=a; c->h[1]+=b; c->h[2]+=cc; c->h[3]+=d;
    c->h[4]+=e; c->h[5]+=f; c->h[6]+=g; c->h[7]+=h;
}

static void sha_init(SHA256_CTX *c)
{
    c->h[0]=0x6a09e667; c->h[1]=0xbb67ae85; c->h[2]=0x3c6ef372; c->h[3]=0xa54ff53a;
    c->h[4]=0x510e527f; c->h[5]=0x9b05688c; c->h[6]=0x1f83d9ab; c->h[7]=0x5be0cd19;
    c->len = 0; c->n = 0;
}

static void sha_update(SHA256_CTX *c, const UINT8 *p, UINT32 n)
{
    c->len += n;
    while (n) {
        UINT32 take = 64 - c->n;
        if (take > n) take = n;
        tls_copy(c->buf + c->n, p, take);
        c->n += take; p += take; n -= take;
        if (c->n == 64) { sha_block(c, c->buf); c->n = 0; }
    }
}

static void sha_final(SHA256_CTX *c, UINT8 out[32])
{
    UINT64 bits = c->len * 8;
    UINT8 pad[72];
    UINT32 pn = (c->n < 56) ? 56 - c->n : 120 - c->n;

    tls_zero(pad, sizeof pad);
    pad[0] = 0x80;
    for (int i = 0; i < 8; i++) pad[pn + i] = (UINT8)(bits >> (56 - i * 8));
    sha_update(c, pad, pn + 8);
    for (int i = 0; i < 8; i++) put32(out + i * 4, c->h[i]);
}

static void sha256(const UINT8 *p, UINT32 n, UINT8 out[32])
{
    SHA256_CTX c;
    sha_init(&c);
    sha_update(&c, p, n);
    sha_final(&c, out);
}

static void hmac_sha256(const UINT8 *key, UINT32 klen, const UINT8 *msg, UINT32 mlen, UINT8 out[32])
{
    UINT8 k[64], ip[64], op[64];
    SHA256_CTX c;

    tls_zero(k, 64);
    if (klen > 64) sha256(key, klen, k);
    else tls_copy(k, key, klen);
    for (int i = 0; i < 64; i++) { ip[i] = (UINT8)(k[i] ^ 0x36); op[i] = (UINT8)(k[i] ^ 0x5c); }
    sha_init(&c); sha_update(&c, ip, 64); sha_update(&c, msg, mlen); sha_final(&c, out);
    sha_init(&c); sha_update(&c, op, 64); sha_update(&c, out, 32); sha_final(&c, out);
}

static void hkdf_extract(const UINT8 *salt, UINT32 slen, const UINT8 *ikm, UINT32 ilen, UINT8 out[32])
{
    hmac_sha256(salt, slen, ikm, ilen, out);
}

static void hkdf_expand_label(const UINT8 *secret, const char *label, const UINT8 *ctx, UINT32 clen, UINT8 *out, UINT32 olen)
{
    UINT8 info[128], t[32], blk[32];
    UINT32 p = 0, ll = 0;

    while (label[ll]) ll++;
    put16(info + p, (UINT16)olen); p += 2;
    info[p++] = (UINT8)(6 + ll);
    const char *pre = "tls13 ";
    for (int i = 0; i < 6; i++) info[p++] = (UINT8)pre[i];
    for (UINT32 i = 0; i < ll; i++) info[p++] = (UINT8)label[i];
    info[p++] = (UINT8)clen;
    for (UINT32 i = 0; i < clen; i++) info[p++] = ctx[i];

    UINT8 prev[32];
    UINT32 done = 0, plen = 0;

    while (done < olen) {
        UINT8 msg[160];
        UINT32 mp = 0;
        for (UINT32 i = 0; i < plen; i++) msg[mp++] = prev[i];
        for (UINT32 i = 0; i < p; i++) msg[mp++] = info[i];
        msg[mp++] = (UINT8)(done / 32 + 1);
        hmac_sha256(secret, 32, msg, mp, blk);
        tls_copy(prev, blk, 32); plen = 32;
        UINT32 take = olen - done > 32 ? 32 : olen - done;
        for (UINT32 i = 0; i < take; i++) out[done + i] = blk[i];
        done += take;
    }
    (void)t;
}

/* ---------------- X25519 (TweetNaCl-style 16-limb field) ---------------- */

typedef long long i64;
typedef UINT64 u64;
typedef struct { i64 v[16]; } GF;

static void gf_car(GF *o)
{
    for (int i = 0; i < 16; i++) {
        o->v[i] += (1LL << 16);
        i64 c = o->v[i] >> 16;
        o->v[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o->v[i] -= c << 16;
    }
}

static void gf_sel(GF *p, GF *q, int b)
{
    i64 c = ~(i64)(b - 1);
    for (int i = 0; i < 16; i++) {
        i64 t = c & (p->v[i] ^ q->v[i]);
        p->v[i] ^= t; q->v[i] ^= t;
    }
}

static void gf_pack(UINT8 *o, const GF *n)
{
    GF m, t;
    for (int i = 0; i < 16; i++) t.v[i] = n->v[i];
    gf_car(&t); gf_car(&t); gf_car(&t);
    for (int j = 0; j < 2; j++) {
        m.v[0] = t.v[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m.v[i] = t.v[i] - 0xffff - ((m.v[i-1] >> 16) & 1);
            m.v[i-1] &= 0xffff;
        }
        m.v[15] = t.v[15] - 0x7fff - ((m.v[14] >> 16) & 1);
        int b = (int)((m.v[15] >> 16) & 1);
        m.v[14] &= 0xffff;
        gf_sel(&t, &m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2*i] = (UINT8)(t.v[i] & 0xff);
        o[2*i+1] = (UINT8)((t.v[i] >> 8) & 0xff);
    }
}

static void gf_unpack(GF *o, const UINT8 *n)
{
    for (int i = 0; i < 16; i++) o->v[i] = n[2*i] + ((i64)n[2*i+1] << 8);
    o->v[15] &= 0x7fff;
}

static void gf_add(GF *o, const GF *a, const GF *b) { for (int i=0;i<16;i++) o->v[i]=a->v[i]+b->v[i]; }
static void gf_sub(GF *o, const GF *a, const GF *b) { for (int i=0;i<16;i++) o->v[i]=a->v[i]-b->v[i]; }

static void gf_mul(GF *o, const GF *a, const GF *b)
{
    i64 t[31];
    for (int i = 0; i < 31; i++) t[i] = 0;
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++) t[i+j] += a->v[i] * b->v[j];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i+16];
    for (int i = 0; i < 16; i++) o->v[i] = t[i];
    gf_car(o); gf_car(o);
}

static void gf_sq(GF *o, const GF *a) { gf_mul(o, a, a); }

static void gf_inv(GF *o, const GF *i)
{
    GF c;
    for (int a = 0; a < 16; a++) c.v[a] = i->v[a];
    for (int a = 253; a >= 0; a--) {
        gf_sq(&c, &c);
        if (a != 2 && a != 4) gf_mul(&c, &c, i);
    }
    for (int a = 0; a < 16; a++) o->v[a] = c.v[a];
}

static void x25519(UINT8 *q, const UINT8 *n, const UINT8 *p)
{
    UINT8 z[32];
    GF x, a, b, c, d, e, f;

    for (int i = 0; i < 31; i++) z[i] = n[i];
    z[31] = (UINT8)((n[31] & 127) | 64);
    z[0] &= 248;
    gf_unpack(&x, p);
    for (int i = 0; i < 16; i++) { b.v[i] = x.v[i]; a.v[i] = c.v[i] = d.v[i] = 0; }
    a.v[0] = d.v[0] = 1;
    for (int i = 254; i >= 0; i--) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        gf_sel(&a, &b, r);
        gf_sel(&c, &d, r);
        gf_add(&e, &a, &c);
        gf_sub(&a, &a, &c);
        gf_add(&c, &b, &d);
        gf_sub(&b, &b, &d);
        gf_sq(&d, &e);
        gf_sq(&f, &a);
        gf_mul(&a, &c, &a);
        gf_mul(&c, &b, &e);
        gf_add(&e, &a, &c);
        gf_sub(&a, &a, &c);
        gf_sq(&b, &a);
        gf_sub(&c, &d, &f);
        GF k121665;
        for (int j = 0; j < 16; j++) k121665.v[j] = 0;
        k121665.v[0] = 0xDB41; k121665.v[1] = 1;
        gf_mul(&a, &c, &k121665);
        gf_add(&a, &a, &d);
        gf_mul(&c, &c, &a);
        gf_mul(&a, &d, &f);
        gf_mul(&d, &b, &x);
        gf_sq(&b, &e);
        gf_sel(&a, &b, r);
        gf_sel(&c, &d, r);
    }
    gf_inv(&c, &c);
    gf_mul(&a, &a, &c);
    gf_pack(q, &a);
}

/* ---------------- AES-128 + GCM ---------------- */

static const UINT8 aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static UINT8 aes_xtime(UINT8 x) { return (UINT8)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

static void aes128_expand(const UINT8 key[16], UINT8 rk[176])
{
    UINT8 rcon = 1;
    tls_copy(rk, key, 16);
    for (int i = 16; i < 176; i += 4) {
        UINT8 t[4];
        for (int j = 0; j < 4; j++) t[j] = rk[i - 4 + j];
        if (i % 16 == 0) {
            UINT8 tmp = t[0];
            t[0] = aes_sbox[t[1]] ^ rcon;
            t[1] = aes_sbox[t[2]];
            t[2] = aes_sbox[t[3]];
            t[3] = aes_sbox[tmp];
            rcon = aes_xtime(rcon);
        }
        for (int j = 0; j < 4; j++) rk[i + j] = (UINT8)(rk[i - 16 + j] ^ t[j]);
    }
}

static void aes128_block(const UINT8 rk[176], const UINT8 in[16], UINT8 out[16])
{
    UINT8 s[16];
    tls_copy(s, in, 16);
    for (int i = 0; i < 16; i++) s[i] ^= rk[i];
    for (int round = 1; round <= 10; round++) {
        for (int i = 0; i < 16; i++) s[i] = aes_sbox[s[i]];
        UINT8 t = s[1]; s[1]=s[5]; s[5]=s[9]; s[9]=s[13]; s[13]=t;
        t = s[2]; s[2]=s[10]; s[10]=t;
        t = s[6]; s[6]=s[14]; s[14]=t;
        t = s[15]; s[15]=s[11]; s[11]=s[7]; s[7]=s[3]; s[3]=t;
        if (round != 10) {
            for (int c = 0; c < 4; c++) {
                UINT8 a0 = s[c*4], a1 = s[c*4+1], a2 = s[c*4+2], a3 = s[c*4+3];
                UINT8 x = (UINT8)(a0 ^ a1 ^ a2 ^ a3);
                s[c*4]   ^= (UINT8)(x ^ aes_xtime((UINT8)(a0 ^ a1)));
                s[c*4+1] ^= (UINT8)(x ^ aes_xtime((UINT8)(a1 ^ a2)));
                s[c*4+2] ^= (UINT8)(x ^ aes_xtime((UINT8)(a2 ^ a3)));
                s[c*4+3] ^= (UINT8)(x ^ aes_xtime((UINT8)(a3 ^ a0)));
            }
        }
        for (int i = 0; i < 16; i++) s[i] ^= rk[round * 16 + i];
    }
    tls_copy(out, s, 16);
}

static void ghash_mul(UINT8 *x, const UINT8 *h)
{
    UINT8 z[16], v[16];
    tls_zero(z, 16);
    tls_copy(v, h, 16);
    for (int i = 0; i < 128; i++) {
        int bit = (x[i >> 3] >> (7 - (i & 7))) & 1;
        if (bit) for (int j = 0; j < 16; j++) z[j] ^= v[j];
        int lsb = v[15] & 1;
        for (int j = 15; j > 0; j--) v[j] = (UINT8)((v[j] >> 1) | (v[j-1] << 7));
        v[0] >>= 1;
        if (lsb) v[0] ^= 0xe1;
    }
    tls_copy(x, z, 16);
}

static void ghash_update(UINT8 *y, const UINT8 *h, const UINT8 *data, UINT32 len)
{
    UINT8 blk[16];
    UINT32 off = 0;

    while (off < len) {
        tls_zero(blk, 16);
        UINT32 take = len - off > 16 ? 16 : len - off;
        for (UINT32 i = 0; i < take; i++) blk[i] = data[off + i];
        for (int i = 0; i < 16; i++) y[i] ^= blk[i];
        ghash_mul(y, h);
        off += 16;
    }
}

static void gcm_crypt(const UINT8 key[16], const UINT8 iv[12], UINT64 seq,
                      const UINT8 *aad, UINT32 aad_len,
                      const UINT8 *in, UINT32 len, UINT8 *out, UINT8 tag[16], int decrypt)
{
    UINT8 rk[176], j0[16], ctr[16], ks[16], h[16], y[16], lenblk[16];
    UINT8 zero[16];

    tls_zero(zero, 16);
    aes128_expand(key, rk);
    aes128_block(rk, zero, h);
    tls_copy(j0, iv, 12);
    for (int i = 0; i < 8; i++) j0[4 + i] ^= (UINT8)(seq >> (56 - i * 8));
    UINT8 jcounter[16];
    tls_copy(jcounter, j0, 12);
    put32(jcounter + 12, 1);

    tls_copy(ctr, jcounter, 16);
    for (UINT32 off = 0; off < len; off += 16) {
        for (int i = 15; i >= 12; i--) {
            ctr[i] = (UINT8)(ctr[i] + 1);
            if (ctr[i]) break;
        }
        aes128_block(rk, ctr, ks);
        UINT32 take = len - off > 16 ? 16 : len - off;
        for (UINT32 i = 0; i < take; i++) out[off + i] = (UINT8)(in[off + i] ^ ks[i]);
    }
    if (!decrypt) {
        tls_zero(y, 16);
        if (aad_len) ghash_update(y, h, aad, aad_len);
        ghash_update(y, h, out, len);
        tls_zero(lenblk, 16);
        UINT64 ab = (UINT64)aad_len * 8, cb = (UINT64)len * 8;
        for (int i = 0; i < 8; i++) { lenblk[i] = (UINT8)(ab >> (56 - i*8)); lenblk[8+i] = (UINT8)(cb >> (56 - i*8)); }
        for (int i = 0; i < 16; i++) y[i] ^= lenblk[i];
        ghash_mul(y, h);
        UINT8 s[16];
        aes128_block(rk, jcounter, s);
        for (int i = 0; i < 16; i++) tag[i] = (UINT8)(y[i] ^ s[i]);
    } else {
        /* compute tag over ciphertext */
        tls_zero(y, 16);
        if (aad_len) ghash_update(y, h, aad, aad_len);
        ghash_update(y, h, in, len);
        tls_zero(lenblk, 16);
        UINT64 ab = (UINT64)aad_len * 8, cb = (UINT64)len * 8;
        for (int i = 0; i < 8; i++) { lenblk[i] = (UINT8)(ab >> (56 - i*8)); lenblk[8+i] = (UINT8)(cb >> (56 - i*8)); }
        for (int i = 0; i < 16; i++) y[i] ^= lenblk[i];
        ghash_mul(y, h);
        UINT8 s[16];
        aes128_block(rk, jcounter, s);
        for (int i = 0; i < 16; i++) tag[i] = (UINT8)(y[i] ^ s[i]);
    }
}

/* ---------------- TLS 1.3 handshake ---------------- */

#define TLS_RX_CAP 33000
typedef struct {
    UINT8 ip[4], mac[6];
    UINT16 port, sport;
    UINT32 snd_nxt, rcv_nxt;
    UINT8 rx[TLS_RX_CAP];
    UINT32 rx_len;
    int fin;
} TLS_CONN;

static UINT32 tls_seed = 0x12345678u;

static void tls_rand(UINT8 *out, UINT32 n)
{
    if (!tls_seed) tls_seed = (UINT32)(ticks * 2654435761u) ^ 0x9e3779b9u;
    for (UINT32 i = 0; i < n; i++) {
        UINT32 x = tls_seed;
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        tls_seed = x;
        out[i] = (UINT8)x;
    }
}

static void tls_tcp_send(TLS_CONN *c, const UINT8 *data, UINT32 len)
{
    UINT32 off = 0;
    while (off < len) {
        UINT32 take = len - off;
        if (take > 1200) take = 1200;
        net_send_tcp(c->mac, c->ip, c->sport, c->port, c->snd_nxt, c->rcv_nxt, 0x18, 8192, data + off, take);
        c->snd_nxt += take;
        off += take;
    }
}

/* pull TCP payload bytes into c->rx; returns bytes appended */
static int tls_tcp_pump(TLS_CONN *c, UINT64 wait_ticks)
{
    UINT64 start = ticks;
    while (ticks - start < wait_ticks) {
        UINT32 n = e1000_recv(net_frame2, NET_FRAME);
        if (!n) continue;
        net_arp_handle(net_frame2, n);
        if (be16(net_frame2 + 12) != 0x0800) continue;
        UINT8 *f = net_frame2;
        if (f[23] != 6) continue;
        UINT32 ihl = (UINT32)(f[14] & 0x0F) * 4;
        if (ihl < 20 || 14 + ihl + 20 > n || !net_ip_eq(f + 26, c->ip) || !net_ip_eq(f + 30, net_ip)) continue;
        if (be16(f + 14 + ihl) != c->port || be16(f + 14 + ihl + 2) != c->sport) continue;
        UINT32 thl = (UINT32)(f[14 + ihl + 12] >> 4) * 4;
        if (thl < 20 || 14 + ihl + thl > n) continue;
        UINT32 seq = be32(f + 14 + ihl + 4);
        UINT32 flags = f[14 + ihl + 13];
        UINT32 ip_tot = be16(f + 16);
        UINT32 end = 14 + ip_tot;
        if (ip_tot < ihl + thl || end > n) end = n;
        UINT32 plen = end > 14 + ihl + thl ? end - (14 + ihl + thl) : 0;
        UINT8 *payload = f + 14 + ihl + thl;
        int ack_needed = 0;
        if (plen) {
            UINT32 skip = 0;
            if (seq > c->rcv_nxt) skip = 0;        /* gap: drop for now */
            else if (seq < c->rcv_nxt) skip = c->rcv_nxt - seq;
            if (skip < plen && seq <= c->rcv_nxt) {
                UINT32 take = plen - skip;
                if (c->rx_len + take <= TLS_RX_CAP) {
                    tls_copy(c->rx + c->rx_len, payload + skip, take);
                    c->rx_len += take;
                    c->rcv_nxt += take;
                }
                ack_needed = 1;
            } else {
                ack_needed = 1;
            }
        }
        if (flags & 0x01) { c->rcv_nxt++; c->fin = 1; ack_needed = 1; }
        if (ack_needed)
            net_send_tcp(c->mac, c->ip, c->sport, c->port, c->snd_nxt, c->rcv_nxt, 0x10, 8192, 0, 0);
        if (c->rx_len) return (int)c->rx_len;
        if (c->fin) return -1;
    }
    return 0;
}

static int tls_stream_wait(TLS_CONN *c, UINT32 need, UINT64 timeout)
{
    UINT64 start = ticks;
    while (c->rx_len < need) {
        if (ticks - start > timeout) return 0;
        int r = tls_tcp_pump(c, timeout - (ticks - start) + 1);

        if (r < 0) return 0;
    }
    return 1;
}

static void tls_rx_consume(TLS_CONN *c, UINT32 n)
{
    if (n >= c->rx_len) { c->rx_len = 0; return; }
    for (UINT32 i = n; i < c->rx_len; i++) c->rx[i - n] = c->rx[i];
    c->rx_len -= n;
}

static int tls_read_record(TLS_CONN *c, UINT8 *rec, UINT32 cap, UINT32 *rlen, UINT64 timeout)
{
    if (!tls_stream_wait(c, 5, timeout)) return 0;
    UINT32 len = ((UINT32)c->rx[3] << 8) | c->rx[4];
    if (len > 16500 || 5 + len > cap) return 0;
    if (!tls_stream_wait(c, 5 + len, timeout)) return 0;
    tls_copy(rec, c->rx, 5 + len);
    *rlen = 5 + len;
    tls_rx_consume(c, 5 + len);
    return 1;
}

static int tls_connect(TLS_CONN *c, const UINT8 *ip, UINT16 port)
{
    UINT8 next[4], mac[6];

    tls_zero((UINT8 *)c, sizeof *c);
    tls_copy(c->ip, ip, 4);
    c->port = port;
    int onlink = ip[0] == net_ip[0] && ip[1] == net_ip[1] && ip[2] == net_ip[2];
    tls_copy(next, onlink ? ip : net_gw, 4);
    if (!net_arp_resolve(next, mac)) return -12;
    tls_copy(c->mac, mac, 6);
    c->sport = (UINT16)(41000 + (net_tcp_id++ % 1800));
    UINT32 isn = 0x30000000u + (UINT32)(ticks * 173) + (UINT32)net_tcp_id * 3571u;
    c->snd_nxt = isn;
    net_send_tcp(c->mac, c->ip, c->sport, c->port, c->snd_nxt, 0, 0x02, 8192, 0, 0);
    UINT64 start = ticks;
    int got = 0;
    while (ticks - start < 500) {
        UINT32 n = e1000_recv(net_frame2, NET_FRAME);
        if (!n) continue;
        net_arp_handle(net_frame2, n);
        if (be16(net_frame2 + 12) != 0x0800) continue;
        UINT8 *f = net_frame2;
        if (f[23] != 6) continue;
        UINT32 ihl = (UINT32)(f[14] & 0x0F) * 4;
        if (ihl < 20 || 14 + ihl + 20 > n || !net_ip_eq(f + 26, c->ip) || !net_ip_eq(f + 30, net_ip)) continue;
        if (be16(f + 14 + ihl) != c->port || be16(f + 14 + ihl + 2) != c->sport) continue;
        UINT32 flags = f[14 + ihl + 13];
        if ((flags & 0x12) == 0x12 && be32(f + 14 + ihl + 8) == c->snd_nxt + 1) {
            c->rcv_nxt = be32(f + 14 + ihl + 4) + 1;
            c->snd_nxt++;
            got = 1;
            break;
        }
    }
    if (!got) return -13;
    net_send_tcp(c->mac, c->ip, c->sport, c->port, c->snd_nxt, c->rcv_nxt, 0x10, 8192, 0, 0);
    return 0;
}

static void tls_tcp_close(TLS_CONN *c)
{
    net_send_tcp(c->mac, c->ip, c->sport, c->port, c->snd_nxt, c->rcv_nxt, 0x11, 8192, 0, 0);
}

typedef struct {
    UINT64 seq;
    UINT8 key[16], iv[12];
} TLS_KEY;

static void tls_make_key(const UINT8 secret[32], TLS_KEY *k)
{
    tls_zero((UINT8 *)k, sizeof *k);
    hkdf_expand_label(secret, "key", 0, 0, k->key, 16);
    hkdf_expand_label(secret, "iv", 0, 0, k->iv, 12);
}

static void tls_encrypt_record(TLS_CONN *c, TLS_KEY *k, UINT8 type, const UINT8 *data, UINT32 len)
{
    UINT8 rec[5 + 1024], inner[1024], tag[16];

    if (len + 1 > sizeof inner) return;
    tls_copy(inner, data, len);
    inner[len] = type;
    UINT32 clen = len + 1 + 16;
    rec[0] = 23; rec[1] = 0x03; rec[2] = 0x03;
    put16(rec + 3, (UINT16)clen);
    gcm_crypt(k->key, k->iv, k->seq, rec, 5, inner, len + 1, rec + 5, tag, 0);
    tls_copy(rec + 5 + len + 1, tag, 16);
    k->seq++;
    tls_tcp_send(c, rec, 5 + clen);
}

static int tls_decrypt_record(TLS_KEY *k, const UINT8 *rec, UINT32 rlen,
                              UINT8 *out, UINT32 cap, UINT32 *plen, UINT8 *ctype)
{
    if (rlen < 5 + 17) return 0;
    UINT32 clen = rlen - 5 - 16;
    if (clen > cap) return 0;
    UINT8 tag[16];
    gcm_crypt(k->key, k->iv, k->seq, rec, 5, rec + 5, clen, out, tag, 1);
    if (!tls_same(tag, rec + 5 + clen, 16)) return 0;
    k->seq++;
    UINT32 n = clen;
    while (n > 0 && out[n - 1] == 0) n--;
    if (!n) return 0;
    *ctype = out[n - 1];
    *plen = n - 1;
    return 1;
}

static int tls_https_get(const char *url, UINT8 *out, UINT32 cap, UINT32 *out_len,
                         int *status_out, char *redirect, int redirect_cap)
{
    char host[64], path[768];
    UINT8 ip[4];
    UINT16 port;
    int rc;

    *out_len = 0;
    if (status_out) *status_out = 0;
    if (redirect && redirect_cap > 0) redirect[0] = 0;
    if (!tls_is_https(url)) return -2;
    rc = url_parse(url, host, sizeof host, &port, path, sizeof path);
    if (rc) return rc;
    if (!net_ready) return -10;
    if (!dns_resolve(host, ip)) return -11;
    slog("[tls] connect ");
    slog(host);
    slog(":");
    slog_dec(port);
    slog("\n");

    static TLS_CONN c;
    static UINT8 rbuf[17000];
    static UINT8 plain[16500];
    static UINT8 transcript[32768];
    static UINT8 hs_stream[16384];
    rc = tls_connect(&c, ip, port);
    if (rc) return rc;

    UINT8 ch[4 + 512];
    UINT8 priv[32], pub[32], base[32], rand32[32], sid[32];
    tls_zero(base, 32); base[0] = 9;
    tls_rand(priv, 32); tls_rand(rand32, 32); tls_rand(sid, 32);
    x25519(pub, priv, base);

    UINT32 p = 0;
    ch[p++] = 1; ch[p++] = 0; ch[p++] = 0; ch[p++] = 0;
    put16(ch + p, 0x0303); p += 2;
    tls_copy(ch + p, rand32, 32); p += 32;
    ch[p++] = 32; tls_copy(ch + p, sid, 32); p += 32;
    put16(ch + p, 2); p += 2; put16(ch + p, 0x1301); p += 2;
    ch[p++] = 1; ch[p++] = 0;
    UINT32 ext_len_pos = p; p += 2;
    UINT32 hsl = 0; while (host[hsl]) hsl++;
    put16(ch + p, 0x0000); p += 2; put16(ch + p, (UINT16)(hsl + 5)); p += 2;
    put16(ch + p, (UINT16)(hsl + 3)); p += 2; ch[p++] = 0; put16(ch + p, (UINT16)hsl); p += 2;
    tls_copy(ch + p, (const UINT8 *)host, hsl); p += hsl;
    put16(ch + p, 0x000a); p += 2; put16(ch + p, 4); p += 2; put16(ch + p, 2); p += 2; put16(ch + p, 0x001d); p += 2;
    put16(ch + p, 0x000d); p += 2; put16(ch + p, 8); p += 2; put16(ch + p, 6); p += 2;
    put16(ch + p, 0x0804); p += 2; put16(ch + p, 0x0403); p += 2; put16(ch + p, 0x0401); p += 2;
    put16(ch + p, 0x002b); p += 2; put16(ch + p, 3); p += 2; ch[p++] = 2; put16(ch + p, 0x0304); p += 2;
    put16(ch + p, 0x0033); p += 2; put16(ch + p, 38); p += 2; put16(ch + p, 36); p += 2;
    put16(ch + p, 0x001d); p += 2; put16(ch + p, 32); p += 2; tls_copy(ch + p, pub, 32); p += 32;
    const char *alpn = "http/1.1";
    put16(ch + p, 0x0010); p += 2; put16(ch + p, 11); p += 2; put16(ch + p, 9); p += 2;
    ch[p++] = 8; tls_copy(ch + p, (const UINT8 *)alpn, 8); p += 8;
    put16(ch + ext_len_pos, (UINT16)(p - ext_len_pos - 2));
    UINT32 hlen = p - 4;
    ch[1] = (UINT8)(hlen >> 16); ch[2] = (UINT8)(hlen >> 8); ch[3] = (UINT8)hlen;

    UINT32 tlen = 0;
    tls_copy(transcript + tlen, ch, p); tlen += p;
    UINT8 rec[600];
    rec[0] = 22; rec[1] = 3; rec[2] = 1; put16(rec + 3, (UINT16)p);
    tls_copy(rec + 5, ch, p);
    tls_tcp_send(&c, rec, 5 + p);

    UINT32 rlen;
    UINT8 server_pub[32];
    int have_sh = 0;
    for (int tries = 0; tries < 4 && !have_sh; tries++) {
        if (!tls_read_record(&c, rbuf, sizeof rbuf, &rlen, 500)) { rc = -16; goto fail; }
        if (rbuf[0] == 20) continue;
        if (rbuf[0] != 22 || rlen < 9 || rbuf[5] != 2) { rc = -16; goto fail; }
        UINT32 blen = ((UINT32)rbuf[6] << 16) | ((UINT32)rbuf[7] << 8) | rbuf[8];
        if (9 + blen > rlen) { rc = -16; goto fail; }
        tls_copy(transcript + tlen, rbuf + 5, 4 + blen); tlen += 4 + blen;
        UINT8 *b = rbuf + 9;
        UINT32 np = 2 + 32;
        UINT32 sl = b[np++]; np += sl;
        if (be16(b + np) != 0x1301) { rc = -17; goto fail; }
        np += 3;
        UINT32 el = be16(b + np); np += 2;
        UINT32 eend = np + el;
        if (eend > blen) eend = blen;
        while (np + 4 <= eend) {
            UINT16 et = be16(b + np); UINT16 ez = be16(b + np + 2);
            np += 4;
            if (et == 0x0033 && ez >= 36 && be16(b + np) == 0x001d && be16(b + np + 2) == 32) {
                tls_copy(server_pub, b + np + 4, 32); have_sh = 1;
            }
            np += ez;
        }
    }
    if (!have_sh) { rc = -16; goto fail; }

    UINT8 shared[32];
    x25519(shared, priv, server_pub);

    UINT8 zero32[32], early[32], derived[32], hs_secret[32], empty_hash[32];
    tls_zero(zero32, 32);
    sha256(0, 0, empty_hash);
    hkdf_extract(zero32, 32, zero32, 32, early);
    hkdf_expand_label(early, "derived", empty_hash, 32, derived, 32);
    hkdf_extract(derived, 32, shared, 32, hs_secret);

    UINT8 th[32];
    sha256(transcript, tlen, th);
    UINT8 c_hs[32], s_hs[32];
    hkdf_expand_label(hs_secret, "c hs traffic", th, 32, c_hs, 32);
    hkdf_expand_label(hs_secret, "s hs traffic", th, 32, s_hs, 32);
    TLS_KEY c_hs_key, s_hs_key;
    tls_make_key(c_hs, &c_hs_key);
    tls_make_key(s_hs, &s_hs_key);

    UINT32 hs_stream_len = 0;
    int got_finished = 0;
    UINT64 deadline = ticks + 800;
    while (!got_finished && ticks < deadline) {
        if (!tls_read_record(&c, rbuf, sizeof rbuf, &rlen, 500)) { rc = -16; goto fail; }
        if (rbuf[0] == 20) continue;
        if (rbuf[0] == 21) { rc = -18; goto fail; }
        if (rbuf[0] != 23) continue;
        UINT32 plen = 0; UINT8 ctype = 0;
        if (!tls_decrypt_record(&s_hs_key, rbuf, rlen, plain, sizeof plain, &plen, &ctype)) { rc = -19; goto fail; }
        if (ctype == 21) { rc = -18; goto fail; }
        if (ctype == 22) {
            if (hs_stream_len + plen > sizeof hs_stream) { rc = -16; goto fail; }
            tls_copy(hs_stream + hs_stream_len, plain, plen);
            hs_stream_len += plen;
            UINT32 off = 0;
            while (hs_stream_len - off >= 4) {
                UINT8 *m = hs_stream + off;
                UINT32 ml = ((UINT32)m[1] << 16) | ((UINT32)m[2] << 8) | m[3];
                if (hs_stream_len - off < 4 + ml) break;
                UINT8 mh[32];
                sha256(transcript, tlen, mh);
                if (m[0] == 20) {
                    UINT8 fk[32], vd[32];
                    hkdf_expand_label(s_hs, "finished", 0, 0, fk, 32);
                    hmac_sha256(fk, 32, mh, 32, vd);
                    if (ml < 32 || !tls_same(vd, m + 4, 32)) { rc = -20; goto fail; }
                    got_finished = 1;
                } else if (m[0] == 8) {
                    slog("[tls] encrypted extensions\n");
                } else if (m[0] == 11) {
                    slog("[tls] certificate ("); slog_dec(ml); slog(" bytes, signatures not verified)\n");
                } else if (m[0] == 15) {
                    slog("[tls] certificate verify (skipped)\n");
                }
                tls_copy(transcript + tlen, m, 4 + ml); tlen += 4 + ml;
                off += 4 + ml;
            }
            if (off) {
                for (UINT32 i = off; i < hs_stream_len; i++) hs_stream[i - off] = hs_stream[i];
                hs_stream_len -= off;
            }
        }
    }
    if (!got_finished) { rc = -16; goto fail; }

    UINT8 master[32], s_app[32], c_app[32];
    hkdf_expand_label(hs_secret, "derived", empty_hash, 32, derived, 32);
    hkdf_extract(derived, 32, zero32, 32, master);
    sha256(transcript, tlen, th);
    hkdf_expand_label(master, "s ap traffic", th, 32, s_app, 32);
    hkdf_expand_label(master, "c ap traffic", th, 32, c_app, 32);
    TLS_KEY s_app_key, c_app_key;
    tls_make_key(s_app, &s_app_key);
    tls_make_key(c_app, &c_app_key);

    UINT8 c_fin_key[32], c_verify[32], c_fin[36];
    hkdf_expand_label(c_hs, "finished", 0, 0, c_fin_key, 32);
    hmac_sha256(c_fin_key, 32, th, 32, c_verify);
    c_fin[0] = 20; c_fin[1] = 0; c_fin[2] = 0; c_fin[3] = 32;
    tls_copy(c_fin + 4, c_verify, 32);
    tls_encrypt_record(&c, &c_hs_key, 22, c_fin, 36);
    slog("[tls] handshake ok (TLS 1.3 AES-128-GCM-SHA256)\n");

    /* HTTP/1.0 request inside TLS application data */
    UINT8 req[1024];
    UINT32 rq = 0;
    const char *a1 = "GET ", *a2 = " HTTP/1.0\r\nHost: ", *a3 = "\r\nUser-Agent: PlasmaOS/1.0\r\nAccept: text/html, */*\r\nConnection: close\r\n\r\n";
    while (*a1 && rq < sizeof req - 1) req[rq++] = (UINT8)*a1++;
    for (int i = 0; path[i] && rq < sizeof req - 1; i++) req[rq++] = (UINT8)path[i];
    while (*a2 && rq < sizeof req - 1) req[rq++] = (UINT8)*a2++;
    for (int i = 0; host[i] && rq < sizeof req - 1; i++) req[rq++] = (UINT8)host[i];
    if (port != 443 && rq < sizeof req - 8) {
        req[rq++] = ':';
        char tmp[6]; int t = 0; UINT16 v = port;
        while (v) { tmp[t++] = (char)('0' + v % 10); v /= 10; }
        while (t--) req[rq++] = (UINT8)tmp[t];
    }
    while (*a3 && rq < sizeof req - 1) req[rq++] = (UINT8)*a3++;
    tls_encrypt_record(&c, &c_app_key, 23, req, rq);

    UINT32 used = 0;
    int hdr_done = 0, chunked = 0, complete = 0;
    UINT32 hdr_off = 0;
    long content_len = -1;
    UINT64 last_rx = ticks;
    deadline = ticks + 1000;
    while (ticks < deadline && !complete) {
        if (!tls_read_record(&c, rbuf, sizeof rbuf, &rlen, 300)) {
            if (used > 0 && ticks - last_rx > 200) break;
            if (c.fin && used > 0) break;
            continue;
        }
        if (rbuf[0] == 20) continue;
        if (rbuf[0] == 21) { if (used) break; rc = -18; goto fail; }
        if (rbuf[0] != 23) continue;
        UINT32 plen = 0; UINT8 ctype = 0;
        if (!tls_decrypt_record(&s_app_key, rbuf, rlen, plain, sizeof plain, &plen, &ctype)) { rc = -19; goto fail; }
        if (ctype == 21) break;
        if (ctype == 22) continue;                  /* NewSessionTicket */
        if (ctype != 23) continue;
        last_rx = ticks;
        UINT32 room = cap > used + 1 ? cap - used - 1 : 0;
        UINT32 take = plen > room ? room : plen;
        tls_copy(out + used, plain, take);
        used += take;
        if (used < cap) out[used] = 0;
        if (!hdr_done) {
            int he = net_strstr((const char *)out, "\r\n\r\n", (const char *)out + used);
            if (he >= 0) {
                char hv[48];
                const char *h = (const char *)out;
                hdr_off = (UINT32)he + 4;
                hdr_done = 1;
                if (net_header_value(h, "Transfer-Encoding", hv, (int)sizeof hv)) {
                    int hl = 0;
                    while (hv[hl]) {
                        char cc = hv[hl];
                        if (cc >= 'A' && cc <= 'Z') cc = (char)(cc + 32);
                        if (cc == 'c' && hv[hl+1] == 'h' && hv[hl+2] == 'u' && hv[hl+3] == 'n' &&
                            hv[hl+4] == 'k' && hv[hl+5] == 'e' && hv[hl+6] == 'd') chunked = 1;
                        hl++;
                    }
                } else if (net_header_value(h, "Content-Length", hv, (int)sizeof hv)) {
                    long cl = 0; int ok = 0;
                    for (int k = 0; hv[k]; k++) {
                        if (hv[k] >= '0' && hv[k] <= '9') { cl = cl * 10 + (hv[k] - '0'); ok = 1; }
                        else break;
                        if (cl > 128L * 1024 * 1024) { cl = -1; ok = 0; break; }
                    }
                    if (ok) content_len = cl;
                }
            }
        }
        if (hdr_done) {
            UINT32 body_now = used > hdr_off ? used - hdr_off : 0;
            if (chunked) { if (net_chunked_done(out + hdr_off, body_now)) complete = 1; }
            else if (content_len >= 0 && body_now >= (UINT32)content_len) complete = 1;
            if (take < plen) complete = 1;
        }
    }
    tls_tcp_close(&c);
    if (used == 0) return -14;

    if (used < cap) out[used] = 0; else { used = cap - 1; out[used] = 0; }
    {
        const char *h = (const char *)out;
        const char *end = h + used;
        int hdr_end = net_strstr(h, "\r\n\r\n", end);
        int status = 0;
        if (hdr_end < 0) return -15;
        if (used >= 12 && h[0]=='H' && h[1]=='T' && h[2]=='T' && h[3]=='P' && h[4]=='/' && h[8]==' ') {
            for (int i = 0; i < 3; i++) {
                if (h[9+i] < '0' || h[9+i] > '9') { status = 0; break; }
                status = status * 10 + (h[9+i] - '0');
            }
        }
        if (status_out) *status_out = status;
        if (redirect && redirect_cap > 1) net_header_value(h, "Location", redirect, redirect_cap);
        UINT32 body_off = (UINT32)hdr_end + 4;
        if (body_off > used) body_off = used;
        {
            char hv[48];
            int is_chunked = 0;
            long cl = -1;
            if (net_header_value(h, "Transfer-Encoding", hv, (int)sizeof hv)) {
                int hl = 0;
                while (hv[hl]) {
                    char cc = hv[hl];
                    if (cc >= 'A' && cc <= 'Z') cc = (char)(cc + 32);
                    if (cc == 'c' && hv[hl+1]=='h' && hv[hl+2]=='u' && hv[hl+3]=='n' && hv[hl+4]=='k' &&
                        hv[hl+5]=='e' && hv[hl+6]=='d') is_chunked = 1;
                    hl++;
                }
            }
            if (!is_chunked && net_header_value(h, "Content-Length", hv, (int)sizeof hv)) {
                long v = 0; int ok = 0;
                for (int k = 0; hv[k]; k++) {
                    if (hv[k] >= '0' && hv[k] <= '9') { v = v * 10 + (hv[k] - '0'); ok = 1; }
                    else break;
                }
                if (ok) cl = v;
            }
            if (is_chunked) {
                UINT32 src = body_off, dst = 0;
                while (src < used) {
                    UINT32 sz = 0; int digits = 0;
                    while (src < used && out[src] != '\r' && out[src] != '\n' && out[src] != ';') {
                        int v = net_hex_val((char)out[src]);
                        if (v < 0) break;
                        sz = sz * 16 + (UINT32)v; src++; digits++;
                    }
                    while (src < used && out[src] != '\n') src++;
                    if (src >= used) break;
                    src++;
                    if (!digits || sz == 0) break;
                    if (src + sz > used) sz = used - src;
                    for (UINT32 i = 0; i < sz; i++) out[dst + i] = out[src + i];
                    dst += sz; src += sz;
                    if (src + 1 < used && out[src] == '\r' && out[src+1] == '\n') src += 2;
                    else if (src < used && out[src] == '\n') src++;
                }
                used = dst;
            } else if (cl >= 0 && (UINT32)cl < used - body_off) {
                used = body_off + (UINT32)cl;
                for (UINT32 i = 0; i < (UINT32)cl; i++) out[i] = out[body_off + i];
            } else {
                used -= body_off;
                for (UINT32 i = 0; i < used; i++) out[i] = out[body_off + i];
            }
        }
        *out_len = used;
        slog("[net] https status "); slog_dec((UINT64)status); slog(", body "); slog_dec(used); slog(" bytes\n");
    }
    return 0;
fail:
    tls_tcp_close(&c);
    return rc;
}
