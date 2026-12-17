/* PlasmaOS network stack - Intel e1000 NIC, ARP, IPv4, UDP/DNS, TCP, HTTP/1.0.
 *
 * Included by kernel.c after the PCI/MMIO helpers. Everything is polled from
 * the main loop / the blocking request path (no NIC interrupts): QEMU's
 * user-mode network (and VirtualBox NAT) use the 10.0.2.0/24 layout, so the
 * guest takes 10.0.2.15, gateway 10.0.2.2 and DNS 10.0.2.3.
 */

#define E1000_CTRL   0x0000
#define E1000_STATUS 0x0008
#define E1000_EERD   0x0014
#define E1000_IMC    0x00D8
#define E1000_RCTL   0x0100
#define E1000_TCTL   0x0400
#define E1000_TIPG   0x0410
#define E1000_RDBAL  0x2800
#define E1000_RDBAH  0x2804
#define E1000_RDLEN  0x2808
#define E1000_RDH    0x2810
#define E1000_RDT    0x2818
#define E1000_TDBAL  0x3800
#define E1000_TDBAH  0x3804
#define E1000_TDLEN  0x3808
#define E1000_TDH    0x3810
#define E1000_TDT    0x3818
#define E1000_RAL0   0x5400
#define E1000_RAH0   0x5404

#define NET_RX_N 32
#define NET_TX_N 16
#define NET_FRAME 2048

typedef struct __attribute__((packed)) {
    UINT64 addr;
    UINT16 len;
    UINT8  csum;
    UINT8  cmd;
    UINT8  status;
    UINT8  css;
    UINT16 special;
} E1000_DESC;

static UINT64 e1000_base;
static int net_ready;
static UINT8 net_mac[6];
static UINT8 net_ip[4]  = { 10, 0, 2, 15 };
static UINT8 net_gw[4]  = { 10, 0, 2, 2 };
static UINT8 net_dns[4] = { 10, 0, 2, 3 };
static E1000_DESC *net_tx_ring, *net_rx_ring;
static UINT8 *net_tx_bufs, *net_rx_bufs;
static UINT32 net_tx_cur, net_rx_cur;
static UINT32 net_ip_id = 1;
static UINT16 net_frames_rx, net_frames_tx;

static UINT8 net_frame[NET_FRAME];
static UINT8 net_frame2[NET_FRAME];

static UINT32 e1000_r(UINT32 off)
{
    return *(volatile UINT32 *)(UINTN)(e1000_base + off);
}

static void e1000_w(UINT32 off, UINT32 v)
{
    *(volatile UINT32 *)(UINTN)(e1000_base + off) = v;
}

static void net_mac_copy(UINT8 *d, const UINT8 *s, int n)
{
    for (int i = 0; i < n; i++) d[i] = s[i];
}

static int net_ip_eq(const UINT8 *a, const UINT8 *b)
{
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

static UINT16 be16(const UINT8 *p)
{
    return (UINT16)(((UINT16)p[0] << 8) | p[1]);
}

static UINT32 be32(const UINT8 *p)
{
    return ((UINT32)p[0] << 24) | ((UINT32)p[1] << 16) | ((UINT32)p[2] << 8) | p[3];
}

static void put16(UINT8 *p, UINT16 v)
{
    p[0] = (UINT8)(v >> 8);
    p[1] = (UINT8)v;
}

static void put32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v >> 24);
    p[1] = (UINT8)(v >> 16);
    p[2] = (UINT8)(v >> 8);
    p[3] = (UINT8)v;
}

static int parse_ipv4(const char *s, UINT8 out[4])
{
    int part = 0, val = 0, digits = 0;

    for (int i = 0; ; i++) {
        char c = s[i];

        if (c >= '0' && c <= '9') {
            val = val * 10 + (c - '0');
            digits++;
            if (val > 255 || digits > 3) return 0;
        } else if (c == '.' || c == 0) {
            if (!digits) return 0;
            out[part++] = (UINT8)val;
            val = 0;
            digits = 0;
            if (c == 0) return part == 4;
            if (part >= 4) return 0;
        } else {
            return 0;
        }
    }
}

static UINT32 net_csum_part(const UINT8 *p, UINT32 len, UINT32 sum)
{
    UINT32 i = 0;

    while (i + 1 < len) {
        sum += ((UINT32)p[i] << 8) | p[i + 1];
        i += 2;
    }
    if (i < len) sum += (UINT32)p[i] << 8;
    return sum;
}

static UINT16 net_csum_fin(UINT32 sum)
{
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return (UINT16)(~sum & 0xFFFFu);
}

/* ---------------- e1000 driver ---------------- */

static void net_init(void)
{
    UINT8 dev = 0xFF, fn = 0xFF;
    UINT32 id = 0, bar0;
    UINT32 ral, rah;

    for (int d = 0; d < 32 && dev == 0xFF; d++) {
        for (int f = 0; f < 8; f++) {
            UINT32 v = pci_read32((UINT8)d, (UINT8)f, 0x00);
            UINT16 vendor, device;
            UINT32 cls;

            if ((v & 0xFFFF) == 0xFFFF) { if (f == 0) break; continue; }
            vendor = (UINT16)(v & 0xFFFF);
            device = (UINT16)(v >> 16);
            if (vendor != 0x8086) continue;
            if (!(device == 0x100E || device == 0x100F || device == 0x10D3 ||
                  device == 0x1004 || device == 0x15A1 || device == 0x15B8))
                continue;
            cls = pci_read32((UINT8)d, (UINT8)f, 0x08);
            if (((cls >> 24) & 0xFF) != 0x02) continue;
            dev = (UINT8)d;
            fn = (UINT8)f;
            id = device;
            break;
        }
    }
    if (dev == 0xFF) {
        slog("[net] no e1000 nic found (browser offline)\n");
        return;
    }

    bar0 = pci_read32(dev, fn, 0x10);
    if (bar0 & 1) {
        slog("[net] e1000 BAR0 is an I/O port, unsupported\n");
        return;
    }
    e1000_base = (UINT64)(bar0 & ~0xFu);
    map_mmio(e1000_base, 0x20000);
    pci_write32(dev, fn, 0x04, pci_read32(dev, fn, 0x04) | 0x00000006);

    e1000_w(E1000_IMC, 0xFFFFFFFF);              /* no interrupts */
    e1000_w(E1000_CTRL, e1000_r(E1000_CTRL) | (1u << 26));   /* reset */
    for (UINT32 i = 0; i < 1000000; i++)
        if (!(e1000_r(E1000_CTRL) & (1u << 26))) break;

    e1000_w(E1000_IMC, 0xFFFFFFFF);

    ral = e1000_r(E1000_RAL0);
    rah = e1000_r(E1000_RAH0);
    if (ral == 0 || ral == 0xFFFFFFFFu || (ral & rah) == 0) {
        /* fall back to the EEPROM words 0..2 */
        for (int w = 0; w < 3; w++) {
            UINT16 word = 0;

            e1000_w(E1000_EERD, (UINT32)(w << 8) | 1);
            for (UINT32 i = 0; i < 100000; i++) {
                UINT32 v = e1000_r(E1000_EERD);

                if (v & 0x10) { word = (UINT16)(v >> 16); break; }
            }
            net_mac[w * 2] = (UINT8)(word & 0xFF);
            net_mac[w * 2 + 1] = (UINT8)(word >> 8);
        }
    } else {
        net_mac[0] = (UINT8)ral;
        net_mac[1] = (UINT8)(ral >> 8);
        net_mac[2] = (UINT8)(ral >> 16);
        net_mac[3] = (UINT8)(ral >> 24);
        net_mac[4] = (UINT8)rah;
        net_mac[5] = (UINT8)(rah >> 8);
    }

    net_tx_ring = (E1000_DESC *)kmalloc_pages(1);
    net_rx_ring = (E1000_DESC *)kmalloc_pages(1);
    net_tx_bufs = (UINT8 *)kmalloc_pages((NET_TX_N * NET_FRAME + 4095) / 4096);
    net_rx_bufs = (UINT8 *)kmalloc_pages((NET_RX_N * NET_FRAME + 4095) / 4096);
    if (!net_tx_ring || !net_rx_ring || !net_tx_bufs || !net_rx_bufs) {
        slog("[net] no memory for e1000 rings\n");
        return;
    }

    for (int i = 0; i < NET_RX_N; i++) {
        net_rx_ring[i].addr = (UINT64)(UINTN)(net_rx_bufs + (UINT32)i * NET_FRAME);
        net_rx_ring[i].status = 0;
        net_rx_ring[i].len = 0;
    }
    for (int i = 0; i < NET_TX_N; i++) {
        net_tx_ring[i].addr = (UINT64)(UINTN)(net_tx_bufs + (UINT32)i * NET_FRAME);
        net_tx_ring[i].status = 1;               /* DD: free */
    }

    e1000_w(E1000_RDBAL, (UINT32)(UINTN)net_rx_ring);
    e1000_w(E1000_RDBAH, 0);
    e1000_w(E1000_RDLEN, NET_RX_N * (UINT32)sizeof(E1000_DESC));
    e1000_w(E1000_RDH, 0);
    net_rx_cur = 0;
    e1000_w(E1000_RDT, NET_RX_N - 1);

    e1000_w(E1000_TDBAL, (UINT32)(UINTN)net_tx_ring);
    e1000_w(E1000_TDBAH, 0);
    e1000_w(E1000_TDLEN, NET_TX_N * (UINT32)sizeof(E1000_DESC));
    e1000_w(E1000_TDH, 0);
    e1000_w(E1000_TDT, 0);
    net_tx_cur = 0;

    e1000_w(E1000_TIPG, 0x0060200Au);
    e1000_w(E1000_TCTL, 0x0004010Au);            /* EN | PSP | CT 0x10 | COLD 64 */
    e1000_w(E1000_RCTL, 0x0400801Eu);            /* EN | SBP | UPE | MPE | BAM | SECRC */
    e1000_w(E1000_CTRL, e1000_r(E1000_CTRL) | (1u << 6));    /* SLU: link up */

    for (UINT32 i = 0; i < 2000000; i++)
        if (e1000_r(E1000_STATUS) & 2) break;

    net_ready = 1;
    slog("[net] e1000 8086:");
    {
        static const char hx[] = "0123456789abcdef";
        char tmp[5];
        int p = 0;

        for (int s = 12; s >= 0; s -= 4) {
            UINT32 nib = (id >> s) & 0xF;
            tmp[p++] = hx[nib];
        }
        tmp[p] = 0;
        slog(tmp);
    }
    slog(" mac ");
    {
        static const char hx[] = "0123456789abcdef";
        char tmp[18];
        int p = 0;

        for (int i = 0; i < 6; i++) {
            tmp[p++] = hx[net_mac[i] >> 4];
            tmp[p++] = hx[net_mac[i] & 15];
            if (i != 5) tmp[p++] = ':';
        }
        tmp[p] = 0;
        slog(tmp);
    }
    slog(" link ");
    slog((e1000_r(E1000_STATUS) & 2) ? "up" : "down");
    slog(", ip 10.0.2.15 gw 10.0.2.2 dns 10.0.2.3\n");
}

static int e1000_tx(const UINT8 *data, UINT32 len)
{
    E1000_DESC *d;

    if (!net_ready || len > NET_FRAME) return 0;
    d = &net_tx_ring[net_tx_cur];
    for (UINT32 i = 0; i < 1000000; i++)
        if (d->status & 1) break;

    net_mac_copy(net_tx_bufs + net_tx_cur * NET_FRAME, data, (int)len);
    d->len = (UINT16)len;
    d->cmd = 0x0B;                               /* EOP | IFCS | RS */
    d->status = 0;
    net_tx_cur = (net_tx_cur + 1) % NET_TX_N;
    e1000_w(E1000_TDT, net_tx_cur);
    for (UINT32 i = 0; i < 1000000; i++)
        if (d->status & 1) break;
    net_frames_tx++;
    return 1;
}

/* poll one received frame; returns its length or 0 */
static UINT32 e1000_recv(UINT8 *out, UINT32 cap)
{
    if (!net_ready) return 0;
    for (int guard = 0; guard < NET_RX_N; guard++) {
        UINT32 idx = net_rx_cur;
        E1000_DESC *d = &net_rx_ring[idx];
        UINT32 len;

        if (!(d->status & 1)) return 0;
        len = d->len;
        if (len > NET_FRAME) len = 0;
        if ((d->status & 2) && len && len <= cap)
            net_mac_copy(out, net_rx_bufs + idx * NET_FRAME, (int)len);
        else
            len = 0;
        d->status = 0;
        d->len = 0;
        net_rx_cur = (idx + 1) % NET_RX_N;
        e1000_w(E1000_RDT, idx);
        if (len) {
            net_frames_rx++;
            return len;
        }
    }
    return 0;
}

/* ---------------- ARP ---------------- */

typedef struct {
    UINT8 ip[4];
    UINT8 mac[6];
    int valid;
} NET_ARP;

static NET_ARP net_arp[8];

static void net_arp_learn(const UINT8 ip[4], const UINT8 mac[6])
{
    for (int i = 0; i < 8; i++) {
        if (net_arp[i].valid && net_ip_eq(net_arp[i].ip, ip)) {
            net_mac_copy(net_arp[i].mac, mac, 6);
            return;
        }
    }
    for (int i = 0; i < 8; i++) {
        if (!net_arp[i].valid) {
            net_mac_copy(net_arp[i].ip, ip, 4);
            net_mac_copy(net_arp[i].mac, mac, 6);
            net_arp[i].valid = 1;
            return;
        }
    }
    net_mac_copy(net_arp[0].ip, ip, 4);
    net_mac_copy(net_arp[0].mac, mac, 6);
    net_arp[0].valid = 1;
}

static int net_arp_lookup(const UINT8 ip[4], UINT8 mac[6])
{
    for (int i = 0; i < 8; i++) {
        if (net_arp[i].valid && net_ip_eq(net_arp[i].ip, ip)) {
            net_mac_copy(mac, net_arp[i].mac, 6);
            return 1;
        }
    }
    return 0;
}

static void net_send_arp_request(const UINT8 ip[4])
{
    UINT8 *f = net_frame;

    for (int i = 0; i < 6; i++) f[i] = 0xFF;
    net_mac_copy(f + 6, net_mac, 6);
    put16(f + 12, 0x0806);
    put16(f + 14, 1);                            /* ethernet */
    put16(f + 16, 0x0800);                       /* IPv4 */
    f[18] = 6; f[19] = 4;
    put16(f + 20, 1);                            /* request */
    net_mac_copy(f + 22, net_mac, 6);
    net_mac_copy(f + 28, net_ip, 4);
    for (int i = 0; i < 6; i++) f[32 + i] = 0;
    net_mac_copy(f + 38, ip, 4);
    e1000_tx(f, 42);
}

static void net_send_arp_reply(const UINT8 to_mac[6], const UINT8 to_ip[4])
{
    UINT8 *f = net_frame;

    net_mac_copy(f, to_mac, 6);
    net_mac_copy(f + 6, net_mac, 6);
    put16(f + 12, 0x0806);
    put16(f + 14, 1);
    put16(f + 16, 0x0800);
    f[18] = 6; f[19] = 4;
    put16(f + 20, 2);                            /* reply */
    net_mac_copy(f + 22, net_mac, 6);
    net_mac_copy(f + 28, net_ip, 4);
    net_mac_copy(f + 32, to_mac, 6);
    net_mac_copy(f + 38, to_ip, 4);
    e1000_tx(f, 42);
}

/* handle an ARP frame if it is one; returns 1 if target resolved now */
static void net_arp_handle(const UINT8 *f, UINT32 len)
{
    UINT16 op;

    if (len < 42 || be16(f + 12) != 0x0806) return;
    if (be16(f + 14) != 1 || be16(f + 16) != 0x0800 || f[18] != 6 || f[19] != 4) return;
    op = be16(f + 20);
    net_arp_learn(f + 28, f + 22);               /* sender proto ip, hardware mac */
    if (op == 1 && net_ip_eq(f + 38, net_ip))
        net_send_arp_reply(f + 22, f + 28);
}

static int net_arp_resolve(const UINT8 ip[4], UINT8 mac[6])
{
    UINT64 t0;

    if (net_arp_lookup(ip, mac)) return 1;
    t0 = ticks;
    net_send_arp_request(ip);
    while (ticks - t0 < 200) {                   /* 2 s */
        UINT32 n = e1000_recv(net_frame2, NET_FRAME);

        if (n) net_arp_handle(net_frame2, n);
        if (net_arp_lookup(ip, mac)) return 1;
    }
    return 0;
}

/* ---------------- IPv4 + UDP ---------------- */

static void net_send_udp(const UINT8 dst_mac[6], const UINT8 dst_ip[4],
                         UINT16 sport, UINT16 dport,
                         const UINT8 *payload, UINT32 plen)
{
    UINT8 *f = net_frame;
    UINT32 total = 20 + 8 + plen;
    UINT32 sum;

    if (total + 14 > NET_FRAME) return;
    net_mac_copy(f, dst_mac, 6);
    net_mac_copy(f + 6, net_mac, 6);
    put16(f + 12, 0x0800);

    f[14] = 0x45;
    f[15] = 0;
    put16(f + 16, (UINT16)total);
    put16(f + 18, (UINT16)(net_ip_id++));
    put16(f + 20, 0x4000);
    f[22] = 64;
    f[23] = 17;                                  /* UDP */
    put16(f + 24, 0);
    net_mac_copy(f + 26, net_ip, 4);
    net_mac_copy(f + 30, dst_ip, 4);
    put16(f + 24, net_csum_fin(net_csum_part(f + 14, 20, 0)));

    put16(f + 34, sport);
    put16(f + 36, dport);
    put16(f + 38, (UINT16)(8 + plen));
    put16(f + 40, 0);
    for (UINT32 i = 0; i < plen; i++) f[42 + i] = payload[i];

    sum = net_csum_part(f + 26, 8, 0);
    sum += 17;
    sum += 8 + plen;
    sum = net_csum_part(f + 34, 8 + plen, sum);
    put16(f + 40, net_csum_fin(sum));
    e1000_tx(f, 14 + total);
}

/* ---------------- DNS ---------------- */

static int dns_skip_name(const UINT8 *p, UINT32 len, UINT32 off, UINT32 *next)
{
    while (off < len) {
        UINT8 c = p[off];

        if (c == 0) { *next = off + 1; return 1; }
        if ((c & 0xC0) == 0xC0) {
            if (off + 1 >= len) return 0;
            *next = off + 2;
            return 1;
        }
        if (off + 1 + c > len) return 0;
        off += 1 + c;
    }
    return 0;
}

static int dns_resolve(const char *host, UINT8 out[4])
{
    UINT8 q[512], mac[6];
    UINT32 qn = 0;
    UINT16 id;
    UINT64 t0;

    if (parse_ipv4(host, out)) return 1;

    id = (UINT16)(0x4000 + (ticks & 0x3FFF));
    for (int i = 0; i < 12; i++) q[qn++] = 0;
    put16(q, id);
    put16(q + 2, 0x0100);                        /* recursion desired */
    put16(q + 4, 1);                             /* QDCOUNT */
    {
        const char *p = host;
        while (*p) {
            const char *dot = p;
            int n = 0;

            while (*dot && *dot != '.') { dot++; n++; }
            if (n <= 0 || n > 63 || qn + 1 + (UINT32)n >= sizeof q - 4) return 0;
            q[qn++] = (UINT8)n;
            for (int i = 0; i < n; i++) q[qn++] = (UINT8)p[i];
            p = *dot ? dot + 1 : dot;
        }
        q[qn++] = 0;
        put16(q + qn, 1); qn += 2;               /* A */
        put16(q + qn, 1); qn += 2;               /* IN */
    }

    if (!net_arp_resolve(net_dns, mac)) {
        slog("[net] dns: no arp for dns server\n");
        return 0;
    }

    for (int attempt = 0; attempt < 2; attempt++) {
        net_send_udp(mac, net_dns, 5353, 53, q, qn);
        t0 = ticks;
        while (ticks - t0 < 300) {
            UINT32 n = e1000_recv(net_frame2, NET_FRAME);
            UINT32 ihl, off, qd, an;
            UINT8 *f, *d, *end;

            if (!n) continue;
            net_arp_handle(net_frame2, n);
            if (be16(net_frame2 + 12) != 0x0800) continue;
            f = net_frame2;
            if (f[23] != 17) continue;
            ihl = (UINT32)(f[14] & 0x0F) * 4;
            if (ihl < 20 || 14 + ihl + 8 > n) continue;
            if (!net_ip_eq(f + 26, net_dns) || !net_ip_eq(f + 30, net_ip)) continue;
            if (be16(f + 14 + ihl) != 53 || be16(f + 14 + ihl + 2) != 5353) continue;
            d = f + 14 + ihl + 8;
            end = f + n;
            {
                UINT32 ip_tot = be16(f + 16);
                UINT8 *e2 = f + 14 + ip_tot;

                if (ip_tot >= ihl + 8 && e2 < end) end = e2;
            }
            if (end - d < 12) continue;
            if (be16(d) != id) continue;
            if ((be16(d + 2) & 0x000F) != 0) continue;   /* rcode */
            qd = be16(d + 4);
            an = be16(d + 6);
            off = 12;
            for (UINT32 j = 0; j < qd; j++) {
                UINT32 nx;

                if (!dns_skip_name(d, (UINT32)(end - d), off, &nx)) break;
                off = nx + 4;
            }
            for (UINT32 j = 0; j < an; j++) {
                UINT32 nx;
                UINT16 type, rdlen;

                if (!dns_skip_name(d, (UINT32)(end - d), off, &nx)) break;
                off = nx;
                if (off + 10 > (UINT32)(end - d)) break;
                type = be16(d + off);
                rdlen = be16(d + off + 8);
                off += 10;
                if (off + rdlen > (UINT32)(end - d)) break;
                if (type == 1 && rdlen == 4) {
                    net_mac_copy(out, d + off, 4);
                    slog("[net] dns ");
                    slog(host);
                    slog(" -> ");
                    for (int k = 0; k < 4; k++) {
                        slog_dec(out[k]);
                        if (k != 3) slog(".");
                    }
                    slog("\n");
                    return 1;
                }
                off += rdlen;
            }
        }
    }
    return 0;
}

/* ---------------- TCP + HTTP/1.0 ---------------- */

static UINT16 net_tcp_id;

static void net_send_tcp(const UINT8 dst_mac[6], const UINT8 dst_ip[4],
                         UINT16 sport, UINT16 dport,
                         UINT32 seq, UINT32 ack, UINT8 flags, UINT16 win,
                         const UINT8 *payload, UINT32 plen)
{
    UINT8 *f = net_frame;
    UINT32 total = 20 + 20 + plen;
    UINT32 sum;

    if (total + 14 > NET_FRAME) return;
    net_mac_copy(f, dst_mac, 6);
    net_mac_copy(f + 6, net_mac, 6);
    put16(f + 12, 0x0800);

    f[14] = 0x45;
    f[15] = 0;
    put16(f + 16, (UINT16)total);
    put16(f + 18, (UINT16)(net_ip_id++));
    put16(f + 20, 0x4000);
    f[22] = 64;
    f[23] = 6;                                   /* TCP */
    put16(f + 24, 0);
    net_mac_copy(f + 26, net_ip, 4);
    net_mac_copy(f + 30, dst_ip, 4);
    put16(f + 24, net_csum_fin(net_csum_part(f + 14, 20, 0)));

    put16(f + 34, sport);
    put16(f + 36, dport);
    put32(f + 38, seq);
    put32(f + 42, ack);
    f[46] = 0x50;                                /* data offset 5 */
    f[47] = flags;
    put16(f + 48, win);
    put16(f + 50, 0);                            /* checksum */
    put16(f + 52, 0);                            /* urgent */
    for (UINT32 i = 0; i < plen; i++) f[54 + i] = payload[i];

    sum = net_csum_part(f + 26, 8, 0);
    sum += 6;
    sum += 20 + plen;
    sum = net_csum_part(f + 34, 20 + plen, sum);
    put16(f + 50, net_csum_fin(sum));
    e1000_tx(f, 14 + total);
}

/* parse a URL; returns 0 ok, -1 bad, -2 https unsupported */
static int url_parse(const char *url, char *host, int hcap, UINT16 *port,
                     char *path, int pcap)
{
    const char *p = url, *slash, *colon;
    int hn = 0, pn = 0;

    /* scheme is case-insensitive (hostnames are not uppercased by the UI font) */
    int https = 0;
    {
        char s0 = p[0], s1 = p[1], s2 = p[2], s3 = p[3], s4 = p[4];

        if (s0 >= 'A' && s0 <= 'Z') s0 = (char)(s0 + 32);
        if (s1 >= 'A' && s1 <= 'Z') s1 = (char)(s1 + 32);
        if (s2 >= 'A' && s2 <= 'Z') s2 = (char)(s2 + 32);
        if (s3 >= 'A' && s3 <= 'Z') s3 = (char)(s3 + 32);
        if (s4 >= 'A' && s4 <= 'Z') s4 = (char)(s4 + 32);
        if (s0 == 'h' && s1 == 't' && s2 == 't' && s3 == 'p' && s4 == 's' &&
            p[5] == ':' && p[6] == '/' && p[7] == '/') {
            https = 1; p += 8;
        } else if (s0 == 'h' && s1 == 't' && s2 == 't' && s3 == 'p' && s4 == ':' &&
                   p[5] == '/' && p[6] == '/') {
            p += 7;
        }
    }
    /* reject control bytes or spaces anywhere in the remainder */
    for (const char *q = p; *q; q++) {
        UINT8 b = (UINT8)*q;

        if (b < 32 || b >= 127 || b == ' ') return -1;
    }
    slash = p;
    while (*slash && *slash != '/') slash++;
    colon = p;
    while (colon < slash && *colon != ':') colon++;
    hn = (int)((colon < slash ? colon : slash) - p);
    if (hn <= 0 || hn >= hcap) return -1;
    for (int i = 0; i < hn; i++) host[i] = p[i];
    host[hn] = 0;
    *port = https ? 443 : 80;
    if (colon < slash) {
        UINT32 v = 0;
        int d = 0;

        for (const char *c = colon + 1; c < slash; c++) {
            if (*c < '0' || *c > '9' || d++ >= 5) return -1;
            v = v * 10 + (UINT32)(*c - '0');
        }
        if (!d || v == 0 || v > 65535) return -1;
        *port = (UINT16)v;
    }
    if (*slash == '/') {
        while (*slash && pn < pcap - 1) path[pn++] = *slash++;
    } else {
        path[pn++] = '/';
    }
    path[pn] = 0;
    return 0;
}

static int net_header_value(const char *hdr, const char *name, char *out, int cap)
{
    int nl = 0;
    const char *p = hdr;

    while (name[nl]) nl++;
    while (*p) {
        int ok = 1;

        for (int i = 0; i < nl; i++) {
            char a = p[i], b = name[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) { ok = 0; break; }
        }
        if (ok && p[nl] == ':') {
            const char *v = p + nl + 1;
            int n = 0;

            while (*v == ' ' || *v == '\t') v++;
            while (*v && *v != '\r' && *v != '\n' && n < cap - 1) out[n++] = *v++;
            out[n] = 0;
            return 1;
        }
        while (*p && *p != '\n') p++;
        if (*p == '\n') p++;
    }
    return 0;
}

static int net_strstr(const char *hay, const char *needle, const char *end)
{
    int nl = 0;

    while (needle[nl]) nl++;
    for (const char *p = hay; p + nl <= end; p++) {
        int ok = 1;

        for (int i = 0; i < nl; i++) if (p[i] != needle[i]) { ok = 0; break; }
        if (ok) return (int)(p - hay);
    }
    return -1;
}

static int net_hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* true once a chunked body has its terminating 0-size chunk */
static int net_chunked_done(const UINT8 *b, UINT32 len)
{
    UINT32 off = 0;

    while (off < len) {
        UINT32 sz = 0, start = off;
        int digits = 0;

        while (off < len && b[off] != '\r' && b[off] != '\n' && b[off] != ';') {
            int v = net_hex_val((char)b[off]);

            if (v < 0) return 0;
            sz = sz * 16 + (UINT32)v;
            if (sz > 8u * 1024 * 1024) return 0;
            off++;
            digits++;
        }
        if (!digits) return 0;
        while (off < len && b[off] != '\n') off++;
        if (off >= len) return 0;
        off++;                                   /* past LF */
        if (sz == 0) return 1;
        if (off + sz > len) return 0;
        off += sz;
        if (off + 1 < len && b[off] == '\r' && b[off + 1] == '\n') off += 2;
        else if (off < len && b[off] == '\n') off++;
        else if (off >= len) return 0;
        (void)start;
    }
    return 0;
}

#include "tls.c"

/* GET an HTTP URL into out (body only). Returns 0 ok, <0 error.
 * status_out receives the HTTP status code; redirect receives Location if any. */
static int http_get(const char *url, UINT8 *out, UINT32 cap, UINT32 *out_len,
                    int *status_out, char *redirect, int redirect_cap)
{
    char host[64], path[768];
    UINT8 ip[4], next[4], mac[6];
    UINT16 port;
    UINT16 sport;
    UINT32 isn, snd_nxt, rcv_nxt = 0;
    int rc;
    UINT64 start, last_rx;
    UINT32 req_len, used = 0;
    UINT8 req[1024];
    int got_syn = 0, fin = 0;

    *out_len = 0;
    if (status_out) *status_out = 0;
    if (redirect && redirect_cap > 0) redirect[0] = 0;

    host[0] = 0;
    path[0] = 0;
    rc = url_parse(url, host, sizeof host, &port, path, sizeof path);
    if (rc) return rc;
    if (!net_ready) return -10;
    if (!dns_resolve(host, ip)) return -11;

    /* next hop: on-link (10.0.2.x) or via gateway */
    {
        int onlink = ip[0] == net_ip[0] && ip[1] == net_ip[1] && ip[2] == net_ip[2];

        net_mac_copy(next, onlink ? ip : net_gw, 4);
    }
    if (!net_arp_resolve(next, mac)) {
        slog("[net] no arp for next hop\n");
        return -12;
    }

    sport = (UINT16)(40000 + (net_tcp_id++ % 2000));
    isn = 0x20000000u + (UINT32)(ticks * 131) + (UINT32)net_tcp_id * 7919u;
    snd_nxt = isn;

    slog("[net] tcp connect ");
    slog(host);
    slog(":");
    slog_dec(port);
    slog(" -> ");
    for (int k = 0; k < 4; k++) {
        slog_dec(ip[k]);
        if (k != 3) slog(".");
    }
    slog("\n");

    net_send_tcp(mac, ip, sport, port, snd_nxt, 0, 0x02, 8192, 0, 0);   /* SYN */
    start = ticks;
    while (ticks - start < 400) {
        UINT32 n = e1000_recv(net_frame2, NET_FRAME);
        UINT8 *f;
        UINT32 ihl, flags;

        if (!n) continue;
        net_arp_handle(net_frame2, n);
        if (be16(net_frame2 + 12) != 0x0800) continue;
        f = net_frame2;
        if (f[23] != 6) continue;
        ihl = (UINT32)(f[14] & 0x0F) * 4;
        if (ihl < 20 || 14 + ihl + 20 > n || !net_ip_eq(f + 26, ip) || !net_ip_eq(f + 30, net_ip)) continue;
        if (be16(f + 14 + ihl) != port || be16(f + 14 + ihl + 2) != sport) continue;
        flags = f[14 + ihl + 13];
        if ((flags & 0x12) == 0x12 && be32(f + 14 + ihl + 8) == snd_nxt + 1) {
            rcv_nxt = be32(f + 14 + ihl + 4) + 1;
            snd_nxt++;
            got_syn = 1;
            break;
        }
    }
    if (!got_syn) {
        slog("[net] tcp syn timeout\n");
        return -13;
    }
    net_send_tcp(mac, ip, sport, port, snd_nxt, rcv_nxt, 0x10, 8192, 0, 0);   /* ACK */

    /* request */
    req_len = 0;
    {
        const char *a = "GET ";
        const char *b = " HTTP/1.0\r\nHost: ";
        const char *c = "\r\nUser-Agent: PlasmaOS/1.0\r\nAccept: text/html, */*\r\nConnection: close\r\n\r\n";

        while (*a && req_len < sizeof req - 1) req[req_len++] = (UINT8)*a++;
        for (int i = 0; path[i] && req_len < sizeof req - 1; i++) req[req_len++] = (UINT8)path[i];
        while (*b && req_len < sizeof req - 1) req[req_len++] = (UINT8)*b++;
        for (int i = 0; host[i] && req_len < sizeof req - 1; i++) req[req_len++] = (UINT8)host[i];
        if (port != 80 && req_len < sizeof req - 6) {
            char tmp[6];
            int t = 0;

            req[req_len++] = ':';
            UINT16 v = port;

            while (v) { tmp[t++] = (char)('0' + v % 10); v = (UINT16)(v / 10); }
            while (t--) req[req_len++] = (UINT8)tmp[t];
        }
        while (*c && req_len < sizeof req - 1) req[req_len++] = (UINT8)*c++;
    }
    net_send_tcp(mac, ip, sport, port, snd_nxt, rcv_nxt, 0x18, 8192, req, req_len);
    snd_nxt += req_len;

    start = ticks;
    last_rx = ticks;
    {
        int hdr_done = 0, chunked = 0, complete = 0;
        UINT32 hdr_off = 0;
        long content_len = -1;

    while (ticks - start < 900 && !complete) {   /* 9 s hard limit */
        UINT32 n = e1000_recv(net_frame2, NET_FRAME);
        UINT8 *f;
        UINT32 ihl, thl, flags, seq, ackv, plen;
        UINT8 *payload;

        if (!n) {
            if (used > 0 && ticks - last_rx > 200) break;   /* 2 s idle after data */
            continue;
        }
        net_arp_handle(net_frame2, n);
        if (be16(net_frame2 + 12) != 0x0800) continue;
        f = net_frame2;
        if (f[23] != 6) continue;
        ihl = (UINT32)(f[14] & 0x0F) * 4;
        if (ihl < 20 || 14 + ihl + 20 > n || !net_ip_eq(f + 26, ip) || !net_ip_eq(f + 30, net_ip)) continue;
        if (be16(f + 14 + ihl) != port || be16(f + 14 + ihl + 2) != sport) continue;
        thl = (UINT32)(f[14 + ihl + 12] >> 4) * 4;
        if (thl < 20 || 14 + ihl + thl > n) continue;
        seq = be32(f + 14 + ihl + 4);
        ackv = be32(f + 14 + ihl + 8);
        flags = f[14 + ihl + 13];
        {
            /* the IP total length excludes Ethernet's 60-byte padding,
             * which would otherwise show up as a fake 6-byte payload */
            UINT32 ip_tot = be16(f + 16);
            UINT32 end = 14 + ip_tot;

            if (ip_tot < ihl + thl || end > n) end = n;
            plen = end > 14 + ihl + thl ? end - (14 + ihl + thl) : 0;
        }
        payload = f + 14 + ihl + thl;
        (void)ackv;

        {
            int ack_needed = 0;

            if (plen && seq == rcv_nxt) {
                UINT32 room = cap > used + 1 ? cap - used - 1 : 0;
                UINT32 take = plen > room ? room : plen;

                for (UINT32 i = 0; i < take; i++) out[used + i] = payload[i];
                used += take;
                rcv_nxt += take;
                ack_needed = 1;
                last_rx = ticks;
                if (take < plen) complete = 1;   /* response did not fit */
            } else if (plen && seq < rcv_nxt) {
                UINT32 skip = rcv_nxt - seq;

                if (skip < plen) {
                    UINT32 take = plen - skip;
                    UINT32 room = cap > used + 1 ? cap - used - 1 : 0;

                    if (take > room) { take = room; complete = 1; }
                    for (UINT32 i = 0; i < take; i++) out[used + i] = payload[skip + i];
                    used += take;
                    rcv_nxt += take;
                    last_rx = ticks;
                }
                ack_needed = 1;
            }
            if (seq == rcv_nxt && plen == 0 && !ack_needed) ack_needed = 0;
            /* look at headers once to learn Content-Length / chunked and stop
             * early when the whole response has arrived */
            if (used > 0) {
                out[used] = 0;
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
                                char c = hv[hl];

                                if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
                                if (c == 'c' && hv[hl + 1] == 'h' && hv[hl + 2] == 'u' &&
                                    hv[hl + 3] == 'n' && hv[hl + 4] == 'k' && hv[hl + 5] == 'e' &&
                                    hv[hl + 6] == 'd')
                                    chunked = 1;
                                hl++;
                            }
                        } else if (net_header_value(h, "Content-Length", hv, (int)sizeof hv)) {
                            long cl = 0;
                            int ok = 0;

                            for (int k = 0; hv[k]; k++) {
                                if (hv[k] >= '0' && hv[k] <= '9') { cl = cl * 10 + (hv[k] - '0'); ok = 1; }
                                else break;
                                if (cl > 128L * 1024 * 1024) { cl = -1; ok = 0; break; }
                            }
                            if (ok) content_len = cl;
                        }
                    }
                }
                if (hdr_done && !complete) {
                    UINT32 body_now = used > hdr_off ? used - hdr_off : 0;

                    if (chunked) {
                        if (net_chunked_done(out + hdr_off, body_now)) complete = 1;
                    } else if (content_len >= 0 && body_now >= (UINT32)content_len) {
                        complete = 1;
                    }
                }
            }
            if (flags & 0x01) {                  /* FIN */
                rcv_nxt++;
                fin = 1;
                ack_needed = 1;
            }
            if (ack_needed)
                net_send_tcp(mac, ip, sport, port, snd_nxt, rcv_nxt, 0x10, 8192, 0, 0);
            if (fin || complete) break;
        }
    }
    (void)hdr_done; (void)chunked; (void)content_len;
    }
    if (got_syn)
        net_send_tcp(mac, ip, sport, port, snd_nxt, rcv_nxt, 0x11, 8192, 0, 0);   /* FIN|ACK */
    (void)fin;
    slog("[net] http got ");
    slog_dec(used);
    slog(" bytes\n");
    if (used == 0) return -14;

    /* terminate the buffer so the header helpers can scan it as a string */
    if (used < cap) out[used] = 0;
    else { used = cap - 1; out[used] = 0; }

    /* status line + headers */
    {
        const char *h = (const char *)out;
        const char *end = h + used;
        int hdr_end = net_strstr(h, "\r\n\r\n", end);
        int status = 0;
        UINT32 body_off;

        if (hdr_end < 0) {
            slog("[net] http no header terminator\n");
            return -15;
        }
        if (used >= 12 && h[0] == 'H' && h[1] == 'T' && h[2] == 'T' && h[3] == 'P' &&
            h[4] == '/' && h[8] == ' ') {
            for (int i = 0; i < 3; i++) {
                if (h[9 + i] < '0' || h[9 + i] > '9') { status = 0; break; }
                status = status * 10 + (h[9 + i] - '0');
            }
        }
        if (status_out) *status_out = status;
        if (redirect && redirect_cap > 1)
            net_header_value(h, "Location", redirect, redirect_cap);
        body_off = (UINT32)hdr_end + 4;
        if (body_off > used) body_off = used;
        {
            char hv[48];
            int is_chunked = 0;
            long cl = -1;

            if (net_header_value(h, "Transfer-Encoding", hv, (int)sizeof hv)) {
                int hl = 0;

                while (hv[hl]) {
                    char c = hv[hl];

                    if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
                    if (c == 'c' && hv[hl + 1] == 'h' && hv[hl + 2] == 'u' &&
                        hv[hl + 3] == 'n' && hv[hl + 4] == 'k' && hv[hl + 5] == 'e' &&
                        hv[hl + 6] == 'd')
                        is_chunked = 1;
                    hl++;
                }
            }
            if (!is_chunked && net_header_value(h, "Content-Length", hv, (int)sizeof hv)) {
                long v = 0;
                int ok = 0;

                for (int k = 0; hv[k]; k++) {
                    if (hv[k] >= '0' && hv[k] <= '9') { v = v * 10 + (hv[k] - '0'); ok = 1; }
                    else break;
                }
                if (ok) cl = v;
            }
            if (is_chunked) {
                /* decode chunked transfer encoding in place */
                UINT32 src = body_off, dst = 0;

                while (src < used) {
                    UINT32 sz = 0;
                    int digits = 0;

                    while (src < used && out[src] != '\r' && out[src] != '\n' && out[src] != ';') {
                        int v = net_hex_val((char)out[src]);

                        if (v < 0) break;
                        sz = sz * 16 + (UINT32)v;
                        src++;
                        digits++;
                    }
                    while (src < used && out[src] != '\n') src++;
                    if (src >= used) break;
                    src++;
                    if (!digits || sz == 0) break;
                    if (src + sz > used) sz = used - src;
                    for (UINT32 i = 0; i < sz; i++) out[dst + i] = out[src + i];
                    dst += sz;
                    src += sz;
                    if (src + 1 < used && out[src] == '\r' && out[src + 1] == '\n') src += 2;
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
        slog("[net] http status ");
        slog_dec((UINT64)status);
        slog(", body ");
        slog_dec(used);
        slog(" bytes\n");
    }
    return 0;
}

/* top-level browser fetch: follows up to 3 plain HTTP redirects */
static int net_http_fetch(const char *url, UINT8 *out, UINT32 cap, UINT32 *out_len,
                          int *status_out, char *final_url, int final_cap)
{
    char cur[768], next[768], loc[768];
    int rc = 0;
    UINT32 n = 0;
    int status = 0;
    int n1 = 0;

    while (url[n1] && n1 < (int)sizeof cur - 1) { cur[n1] = url[n1]; n1++; }
    cur[n1] = 0;

    for (int hop = 0; hop < 4; hop++) {
        int cur_https = cur[0]=='h' && cur[1]=='t' && cur[2]=='t' && cur[3]=='p' && cur[4]=='s' && cur[5]==':';
        rc = cur_https ? tls_https_get(cur, out, cap, &n, &status, loc, sizeof loc)
                       : http_get(cur, out, cap, &n, &status, loc, sizeof loc);
        if (rc) break;
        if ((status == 301 || status == 302 || status == 303 || status == 307 || status == 308) && loc[0]) {
            /* absolute Location only; https redirects report unsupported */
            int ni = 0;

            for (int i = 0; loc[i] && ni < (int)sizeof next - 1; i++) next[ni++] = loc[i];
            next[ni] = 0;
            if (next[0] == '/') {
                /* relative redirect: reuse the old scheme+host */
                char host[64], path[768];
                UINT16 port;
                int p = 0;

                if (url_parse(cur, host, sizeof host, &port, path, sizeof path) == 0) {
                    const char *pre = cur_https ? "https://" : "http://";
                    p = 0;
                    while (*pre && p < (int)sizeof next - 1) next[p++] = *pre++;
                    for (int i = 0; host[i] && p < (int)sizeof next - 1; i++) next[p++] = host[i];
                    if (port != (cur_https ? 443 : 80)) {
                        char pb[8];
                        int pd = 0;
                        UINT16 v = port;
                        char tmp[6];
                        int t = 0;

                        while (v) { tmp[t++] = (char)('0' + v % 10); v /= 10; }
                        while (t--) pb[pd++] = tmp[t];
                        if (p + 1 + pd < (int)sizeof next - 1) {
                            next[p++] = ':';
                            for (int i = 0; i < pd; i++) next[p++] = pb[i];
                        }
                    }
                    for (int i = 0; loc[i] && p < (int)sizeof next - 1; i++) next[p++] = loc[i];
                    next[p] = 0;
                }
            }
            slog("[net] redirect -> ");
            slog(next);
            slog("\n");
            {
                int ci = 0;

                for (int i = 0; next[i] && ci < (int)sizeof cur - 1; i++) cur[ci++] = next[i];
                cur[ci] = 0;
            }
            continue;
        }
        break;
    }
    if (rc == 0) {
        if (final_url && final_cap > 0) {
            int i = 0;

            while (cur[i] && i < final_cap - 1) { final_url[i] = cur[i]; i++; }
            final_url[i] = 0;
        }
        *out_len = n;
        if (status_out) *status_out = status;
    }
    return rc;
}
