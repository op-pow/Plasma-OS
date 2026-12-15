/* Browser image loading + decoders (PNG first, then baseline JPEG).
 * Included from browser.c after the globals; uses net_http_fetch and the
 * browser image pool, both reset on every navigation. */

typedef struct {
    UINT32 w, h;
    UINT8 *px;                   /* RGBA, 4 bytes per pixel */
} BImage;

#define BROW_IMG_CACHE 12
#define BROW_IMG_FETCH_CAP (8 * 1024 * 1024)
#define BROW_IMG_POOL_CAP  (48 * 1024 * 1024)

typedef struct {
    char url[BROW_URL_MAX];
    BImage img;
    UINT8 state;                 /* 0 empty, 1 ok, 2 failed */
} BImgSlot;

static BImgSlot brow_imgs[BROW_IMG_CACHE];
static int brow_img_n;
static UINT8 *brow_img_buf;
static UINT8 *brow_img_pool;
static UINT32 brow_img_pool_used;

static void brow_img_reset(void)
{
    brow_img_n = 0;
    brow_img_pool_used = 0;
    for (int i = 0; i < BROW_IMG_CACHE; i++) brow_imgs[i].state = 0;
}

static void *brow_img_pool_alloc(UINT32 n)
{
    n = (n + 7u) & ~7u;
    if (!brow_img_pool || brow_img_pool_used + n > BROW_IMG_POOL_CAP) return 0;
    void *p = brow_img_pool + brow_img_pool_used;

    brow_img_pool_used += n;
    return p;
}

/* ---- tiny DEFLATE/zlib inflater (stored, fixed and dynamic Huffman) ---- */

typedef struct {
    const UINT8 *src;
    UINT32 len, pos;
    UINT32 bitbuf;
    int bitcnt;
    int err;
} INFL;

static UINT32 infl_bits(INFL *z, int n)
{
    while (z->bitcnt < n) {
        if (z->pos >= z->len) { z->err = 1; return 0; }
        z->bitbuf |= (UINT32)z->src[z->pos++] << z->bitcnt;
        z->bitcnt += 8;
    }
    UINT32 v = z->bitbuf & ((1u << n) - 1u);

    z->bitbuf >>= n;
    z->bitcnt -= n;
    return v;
}

typedef struct {
    UINT16 count[16];
    UINT16 symbol[320];
} INFL_HUFF;

static int infl_build(INFL_HUFF *h, const UINT8 *lens, int n)
{
    UINT16 offs[16];
    int left = 1;

    for (int i = 0; i < 16; i++) h->count[i] = 0;
    for (int i = 0; i < n; i++) {
        if (lens[i] > 15) return 0;
        h->count[lens[i]]++;
    }
    if (h->count[0] == n) { h->symbol[0] = 0; return 1; }
    for (int len = 1; len <= 15; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0) return 0;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = (UINT16)(offs[len] + h->count[len]);
    for (int i = 0; i < n; i++) {
        if (lens[i]) h->symbol[offs[lens[i]]++] = (UINT16)i;
    }
    return 1;
}

static int infl_decode(INFL *z, const INFL_HUFF *h)
{
    int code = 0, first = 0, index = 0;

    for (int len = 1; len <= 15; len++) {
        if (z->err) return -1;
        code |= (int)infl_bits(z, 1);
        int count = h->count[len];

        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    z->err = 1;
    return -1;
}

static int inflate_zlib(const UINT8 *src, UINT32 slen, UINT8 *dst, UINT32 dcap, UINT32 *dlen)
{
    static const UINT16 len_base[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,
        67,83,99,115,131,163,195,227,258
    };
    static const UINT8 len_ext[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static const UINT16 dist_base[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static const UINT8 dist_ext[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    static const UINT8 cl_order[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };
    INFL z;

    if (slen < 2) return 0;
    /* zlib header: CMF/FLG, deflate stream starts at byte 2 */
    z.src = src + 2;
    z.len = slen - 2;
    z.pos = 0; z.bitbuf = 0; z.bitcnt = 0; z.err = 0;
    UINT32 out = 0;
    int final = 0;

    while (!final && !z.err) {
        final = (int)infl_bits(&z, 1);
        int type = (int)infl_bits(&z, 2);

        if (type == 0) {
            z.bitbuf = 0; z.bitcnt = 0;
            if (z.pos + 4 > z.len) { z.err = 1; break; }
            UINT32 n = (UINT32)z.src[z.pos] | ((UINT32)z.src[z.pos + 1] << 8);
            UINT32 nn = (UINT32)z.src[z.pos + 2] | ((UINT32)z.src[z.pos + 3] << 8);

            z.pos += 4;
            if ((n ^ 0xFFFFu) != nn || z.pos + n > z.len || out + n > dcap) { z.err = 1; break; }
            memcpy(dst + out, z.src + z.pos, n);
            z.pos += n;
            out += n;
            continue;
        }
        INFL_HUFF lh, dh;
        if (type == 1) {
            UINT8 ll[288], dl[32];
            for (int i = 0; i < 144; i++) ll[i] = 8;
            for (int i = 144; i < 256; i++) ll[i] = 9;
            for (int i = 256; i < 280; i++) ll[i] = 7;
            for (int i = 280; i < 288; i++) ll[i] = 8;
            for (int i = 0; i < 32; i++) dl[i] = 5;
            if (!infl_build(&lh, ll, 288) || !infl_build(&dh, dl, 32)) { z.err = 1; break; }
        } else if (type == 2) {
            int hlit = (int)infl_bits(&z, 5) + 257;
            int hdist = (int)infl_bits(&z, 5) + 1;
            int hclen = (int)infl_bits(&z, 4) + 4;
            UINT8 cl[19], lens[320];
            for (int i = 0; i < 19; i++) cl[i] = 0;
            for (int i = 0; i < hclen; i++) cl[cl_order[i]] = (UINT8)infl_bits(&z, 3);
            INFL_HUFF ch;
            if (!infl_build(&ch, cl, 19)) { z.err = 1; break; }
            int idx = 0;
            while (idx < hlit + hdist && !z.err) {
                int sym = infl_decode(&z, &ch);
                if (sym < 0) break;
                if (sym < 16) lens[idx++] = (UINT8)sym;
                else if (sym == 16) {
                    if (!idx) { z.err = 1; break; }
                    int reps = (int)infl_bits(&z, 2) + 3;
                    UINT8 prev = lens[idx - 1];
                    while (reps-- && idx < hlit + hdist) lens[idx++] = prev;
                } else if (sym == 17) {
                    int reps = (int)infl_bits(&z, 3) + 3;
                    while (reps-- && idx < hlit + hdist) lens[idx++] = 0;
                } else if (sym == 18) {
                    int reps = (int)infl_bits(&z, 7) + 11;
                    while (reps-- && idx < hlit + hdist) lens[idx++] = 0;
                }
            }
            if (z.err || idx != hlit + hdist ||
                !infl_build(&lh, lens, hlit) || !infl_build(&dh, lens + hlit, hdist)) {
                z.err = 1; break;
            }
        } else { z.err = 1; break; }

        for (;;) {
            int sym = infl_decode(&z, &lh);
            if (sym < 0) { z.err = 1; break; }
            if (sym < 256) {
                if (out >= dcap) { z.err = 1; break; }
                dst[out++] = (UINT8)sym;
            } else if (sym == 256) {
                break;
            } else {
                sym -= 257;
                if (sym >= 29) { z.err = 1; break; }
                int len = len_base[sym] + (int)infl_bits(&z, len_ext[sym]);
                int dsym = infl_decode(&z, &dh);
                if (dsym < 0 || dsym >= 30) { z.err = 1; break; }
                int dist = dist_base[dsym] + (int)infl_bits(&z, dist_ext[dsym]);
                if (dist <= 0 || (UINT32)dist > out || out + (UINT32)len > dcap) { z.err = 1; break; }
                while (len--) {
                    dst[out] = dst[out - dist];
                    out++;
                }
            }
        }
    }
    if (z.err) return 0;
    *dlen = out;
    return 1;
}

/* ---- PNG ---- */

static UINT32 png_be32(const UINT8 *p)
{
    return ((UINT32)p[0] << 24) | ((UINT32)p[1] << 16) | ((UINT32)p[2] << 8) | p[3];
}

static UINT8 paeth(UINT8 a, UINT8 b, UINT8 c)
{
    int p = (int)a + (int)b - (int)c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;

    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

static int png_decode(UINT8 *src, UINT32 len, BImage *out)
{
    static const UINT8 sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    UINT32 w = 0, h = 0, bit = 0, ct = 0, inter = 0;
    UINT8 pal[256 * 3], pal_a[256];
    int has_pal = 0;
    UINT32 pos = 8;

    if (len < 33) return 0;
    for (int i = 0; i < 8; i++) if (src[i] != sig[i]) return 0;
    for (int i = 0; i < 256; i++) pal_a[i] = 255;

    /* compact IDAT payloads in place to form one zlib stream */
    UINT32 idat_len = 0;
    while (pos + 12 <= len) {
        UINT32 clen = png_be32(src + pos);
        const UINT8 *ctyp = src + pos + 4;
        const UINT8 *data = src + pos + 8;
        if (clen > len - pos - 12) break;
        int is_ihdr = ctyp[0]=='I' && ctyp[1]=='H' && ctyp[2]=='D' && ctyp[3]=='R';
        int is_plte = ctyp[0]=='P' && ctyp[1]=='L' && ctyp[2]=='T' && ctyp[3]=='E';
        int is_trns = ctyp[0]=='t' && ctyp[1]=='R' && ctyp[2]=='N' && ctyp[3]=='S';
        int is_idat = ctyp[0]=='I' && ctyp[1]=='D' && ctyp[2]=='A' && ctyp[3]=='T';
        int is_iend = ctyp[0]=='I' && ctyp[1]=='E' && ctyp[2]=='N' && ctyp[3]=='D';
        if (is_ihdr && clen >= 13) {
            w = png_be32(data); h = png_be32(data + 4);
            bit = data[8]; ct = data[9]; inter = data[12];
        } else if (is_plte && clen >= 3) {
            UINT32 n = clen / 3;
            if (n > 256) n = 256;
            memcpy(pal, data, n * 3);
            has_pal = 1;
        } else if (is_trns) {
            UINT32 n = clen > 256 ? 256 : clen;
            memcpy(pal_a, data, n);
        } else if (is_idat) {
            if (idat_len != pos + 8) memmove(src + idat_len, data, clen);
            idat_len += clen;
        } else if (is_iend) {
            break;
        }
        pos += 12 + clen;
    }
    if (!w || !h || !idat_len || inter || bit < 8) return 0;
    if (w > 4096 || h > 4096) return 0;
    int channels;
    if (ct == 0) channels = 1;
    else if (ct == 2) channels = 3;
    else if (ct == 3) channels = 1;
    else if (ct == 4) channels = 2;
    else if (ct == 6) channels = 4;
    else return 0;
    if (ct == 3 && !has_pal) return 0;
    int sample = bit / 8;                 /* 1 or 2 bytes */
    if (bit != 8 && bit != 16) return 0;
    UINT32 raw_row = w * channels * sample;
    UINT64 raw_size = (UINT64)h * (raw_row + 1);
    if (raw_size > BROW_IMG_POOL_CAP) return 0;
    UINT8 *raw = (UINT8 *)brow_img_pool_alloc((UINT32)raw_size);
    if (!raw) return 0;
    UINT32 raw_len = 0;
    if (!inflate_zlib(src, idat_len, raw, (UINT32)raw_size, &raw_len)) return 0;
    if (raw_len < raw_size) return 0;

    UINT64 px_bytes = (UINT64)w * h * 4;
    if (px_bytes > BROW_IMG_POOL_CAP) return 0;
    UINT8 *rgba = (UINT8 *)brow_img_pool_alloc((UINT32)px_bytes);
    if (!rgba) return 0;

    int bpp = channels * sample;
    for (UINT32 y = 0; y < h; y++) {
        UINT8 *row = raw + (UINT64)y * (raw_row + 1);
        UINT8 f = row[0];
        UINT8 *p = row + 1;
        UINT8 *prev = y ? raw + (UINT64)(y - 1) * (raw_row + 1) + 1 : 0;

        for (UINT32 i = 0; i < raw_row; i++) {
            int a = i >= (UINT32)bpp ? p[i - bpp] : 0;
            int b = prev ? prev[i] : 0;
            int c = (prev && i >= (UINT32)bpp) ? prev[i - bpp] : 0;
            if (f == 1) p[i] = (UINT8)(p[i] + a);
            else if (f == 2) p[i] = (UINT8)(p[i] + b);
            else if (f == 3) p[i] = (UINT8)(p[i] + ((a + b) >> 1));
            else if (f == 4) p[i] = (UINT8)(p[i] + paeth((UINT8)a, (UINT8)b, (UINT8)c));
        }
        UINT8 *dst = rgba + (UINT64)y * w * 4;
        for (UINT32 x = 0; x < w; x++) {
            UINT8 r = 0, g = 0, b = 0, a = 255;
            UINT8 *s = p + x * bpp;
            if (sample == 2) {
                /* 16-bit samples: use the high byte */
                if (ct == 0) { r = g = b = s[0]; }
                else if (ct == 2) { r = s[0]; g = s[2]; b = s[4]; }
                else if (ct == 4) { r = g = b = s[0]; a = s[2]; }
                else if (ct == 6) { r = s[0]; g = s[2]; b = s[4]; a = s[6]; }
                else if (ct == 3) {
                    UINT32 idx = s[0];
                    if (idx < 256) { r = pal[idx*3]; g = pal[idx*3+1]; b = pal[idx*3+2]; a = pal_a[idx]; }
                }
            } else {
                if (ct == 0) { r = g = b = s[0]; }
                else if (ct == 2) { r = s[0]; g = s[1]; b = s[2]; }
                else if (ct == 3) {
                    UINT32 idx = s[0];
                    if (idx < 256) { r = pal[idx*3]; g = pal[idx*3+1]; b = pal[idx*3+2]; a = pal_a[idx]; }
                } else if (ct == 4) { r = g = b = s[0]; a = s[1]; }
                else if (ct == 6) { r = s[0]; g = s[1]; b = s[2]; a = s[3]; }
            }
            dst[x*4] = r; dst[x*4+1] = g; dst[x*4+2] = b; dst[x*4+3] = a;
        }
    }
    out->w = w; out->h = h; out->px = rgba;
    return 1;
}

static BImage *brow_img_get(const char *url)
{
    for (int i = 0; i < brow_img_n; i++) {
        if (b_streq(brow_imgs[i].url, url))
            return brow_imgs[i].state == 1 ? &brow_imgs[i].img : 0;
    }
    if (brow_img_n >= BROW_IMG_CACHE || !brow_img_buf) return 0;
    BImgSlot *slot = &brow_imgs[brow_img_n++];

    int n = 0;
    while (url[n] && n < BROW_URL_MAX - 1) { slot->url[n] = url[n]; n++; }
    slot->url[n] = 0;
    slot->state = 2;
    if (!b_strieq_n(url, "http://", 7) && !b_strieq_n(url, "https://", 8)) {
        slog("[browser] img ");
        slog(url);
        slog(" -> unsupported scheme\n");
        return 0;
    }

    UINT32 got = 0;
    int status = 0;
    char final[BROW_URL_MAX];
    int rc = net_http_fetch(url, brow_img_buf, BROW_IMG_FETCH_CAP, &got, &status, final, (int)sizeof final);

    slog("[browser] img ");
    slog(url);
    slog(" -> ");
    slog_dec(rc < 0 ? 0 : (UINT64)status);
    slog(", ");
    slog_dec(got);
    slog(" bytes");
    if (rc != 0 || got < 16) { slog(" (fetch failed)\n"); return 0; }

    int ok = 0;
    const char *kind = "?";
    if (got >= 8 && brow_img_buf[0] == 0x89 && brow_img_buf[1] == 'P' &&
        brow_img_buf[2] == 'N' && brow_img_buf[3] == 'G') {
        kind = "png";
        ok = png_decode(brow_img_buf, got, &slot->img);
    }
    if (!ok) {
        slog(" ("); slog(kind); slog(" decode failed)\n");
        return 0;
    }
    slot->state = 1;
    slog(" ("); slog(kind); slog(" ");
    slog_dec(slot->img.w); slog("x"); slog_dec(slot->img.h); slog(")\n");
    return &slot->img;
}
