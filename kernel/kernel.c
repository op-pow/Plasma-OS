/* PlasmaOS kernel - our own code in ring 0, no firmware services.
 *
 * The UEFI application has already called ExitBootServices by the time _start
 * runs: every firmware call from here on would be illegal. So this file must be
 * self-contained: its own stack, its own page tables, its own IDT, its own font.
 */
#include "bootinfo.h"

#define ALIGN_UP(x, a)  (((x) + ((UINT64)(a) - 1)) & ~((UINT64)(a) - 1))
#define MAX_PD          64          /* 64 GiB of 2 MiB pages */

static BOOT_INFO *bi;

/* ---------------- serial: the only debug channel after ExitBootServices ---------------- */

static void outb(UINT16 port, UINT8 value)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static UINT8 inb(UINT16 port)
{
    UINT8 value;

    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

#define COM1 0x3F8

static void serial_init(void)
{
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x80);
    outb(COM1 + 0, 0x01);      /* 115200 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);
    outb(COM1 + 2, 0xC7);
    outb(COM1 + 4, 0x0B);
}

static void slog(const char *s)
{
    while (*s) {
        while (!(inb(COM1 + 5) & 0x20)) { }
        outb(COM1, (UINT8)*s++);
    }
}

/* ---------------- framebuffer ---------------- */

static UINT32 fb_rgb(UINT8 r, UINT8 g, UINT8 b)
{
    if (bi->fb_bgr) return ((UINT32)r << 16) | ((UINT32)g << 8) | (UINT32)b;
    return ((UINT32)b << 16) | ((UINT32)g << 8) | (UINT32)r;
}

static void fb_rect(UINT32 x, UINT32 y, UINT32 w, UINT32 h, UINT32 color)
{
    for (UINT32 j = 0; j < h; j++) {
        UINT32 py = y + j;
        UINT32 *row;

        if (py >= bi->fb_height) break;
        row = (UINT32 *)(UINTN)bi->fb_base + (UINT64)py * bi->fb_stride;
        for (UINT32 i = 0; i < w; i++) {
            UINT32 px = x + i;
            if (px >= bi->fb_width) break;
            row[px] = color;
        }
    }
}

static void fb_clear(UINT32 color)
{
    fb_rect(0, 0, bi->fb_width, bi->fb_height, color);
}

/* ---------------- 5x7 font, bit 0 = top row ---------------- */

static const UINT8 FONT[][5] = {
    { 0x7E, 0x11, 0x11, 0x11, 0x7E }, /* A */
    { 0x7F, 0x49, 0x49, 0x49, 0x36 }, /* B */
    { 0x3E, 0x41, 0x41, 0x41, 0x22 }, /* C */
    { 0x7F, 0x41, 0x41, 0x22, 0x1C }, /* D */
    { 0x7F, 0x49, 0x49, 0x49, 0x41 }, /* E */
    { 0x7F, 0x09, 0x09, 0x09, 0x01 }, /* F */
    { 0x3E, 0x41, 0x49, 0x49, 0x7A }, /* G */
    { 0x7F, 0x08, 0x08, 0x08, 0x7F }, /* H */
    { 0x00, 0x41, 0x7F, 0x41, 0x00 }, /* I */
    { 0x20, 0x40, 0x41, 0x3F, 0x01 }, /* J */
    { 0x7F, 0x08, 0x14, 0x22, 0x41 }, /* K */
    { 0x7F, 0x40, 0x40, 0x40, 0x40 }, /* L */
    { 0x7F, 0x02, 0x0C, 0x02, 0x7F }, /* M */
    { 0x7F, 0x04, 0x08, 0x10, 0x7F }, /* N */
    { 0x3E, 0x41, 0x41, 0x41, 0x3E }, /* O */
    { 0x7F, 0x09, 0x09, 0x09, 0x06 }, /* P */
    { 0x3E, 0x41, 0x51, 0x21, 0x5E }, /* Q */
    { 0x7F, 0x09, 0x19, 0x29, 0x46 }, /* R */
    { 0x46, 0x49, 0x49, 0x49, 0x31 }, /* S */
    { 0x01, 0x01, 0x7F, 0x01, 0x01 }, /* T */
    { 0x3F, 0x40, 0x40, 0x40, 0x3F }, /* U */
    { 0x1F, 0x20, 0x40, 0x20, 0x1F }, /* V */
    { 0x3F, 0x40, 0x38, 0x40, 0x3F }, /* W */
    { 0x63, 0x14, 0x08, 0x14, 0x63 }, /* X */
    { 0x07, 0x08, 0x70, 0x08, 0x07 }, /* Y */
    { 0x61, 0x51, 0x49, 0x45, 0x43 }, /* Z */
    { 0x3E, 0x51, 0x49, 0x45, 0x3E }, /* 0 */
    { 0x00, 0x42, 0x7F, 0x40, 0x00 }, /* 1 */
    { 0x42, 0x61, 0x51, 0x49, 0x46 }, /* 2 */
    { 0x21, 0x41, 0x45, 0x4B, 0x31 }, /* 3 */
    { 0x18, 0x14, 0x12, 0x7F, 0x10 }, /* 4 */
    { 0x27, 0x45, 0x45, 0x45, 0x39 }, /* 5 */
    { 0x3C, 0x4A, 0x49, 0x49, 0x30 }, /* 6 */
    { 0x01, 0x71, 0x09, 0x05, 0x03 }, /* 7 */
    { 0x36, 0x49, 0x49, 0x49, 0x36 }, /* 8 */
    { 0x06, 0x49, 0x49, 0x29, 0x1E }, /* 9 */
    { 0x00, 0x00, 0x00, 0x00, 0x00 }, /* space */
    { 0x00, 0x03, 0x03, 0x00, 0x00 }, /* . */
    { 0x08, 0x08, 0x08, 0x08, 0x08 }, /* - */
    { 0x00, 0x36, 0x00, 0x36, 0x00 }, /* : */
    { 0x20, 0x10, 0x08, 0x04, 0x02 }, /* / */
    { 0x00, 0x41, 0x22, 0x14, 0x08 }, /* > */
    { 0x08, 0x14, 0x22, 0x41, 0x00 }, /* < */
    { 0x14, 0x14, 0x14, 0x14, 0x14 }, /* = */
    { 0x00, 0x1C, 0x22, 0x41, 0x00 }, /* ( */
    { 0x00, 0x41, 0x22, 0x1C, 0x00 }, /* ) */
    { 0x08, 0x08, 0x3E, 0x08, 0x08 }, /* + */
    { 0x23, 0x13, 0x08, 0x64, 0x62 }, /* % */
    { 0x00, 0x00, 0x7F, 0x00, 0x00 }, /* | */
    { 0x00, 0x50, 0x30, 0x00, 0x00 }, /* ? */
    { 0x00, 0x07, 0x00, 0x00, 0x00 }, /* ' */
};

static int glyph_index(char c)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= '0' && c <= '9') return 26 + (c - '0');

    switch (c) {
    case ' ': return 36;
    case '.': return 37;
    case ',': return 37;
    case '-': return 38;
    case ':': return 39;
    case '/': return 40;
    case '>': return 41;
    case '<': return 42;
    case '=': return 43;
    case '(': return 44;
    case ')': return 45;
    case '+': return 46;
    case '%': return 47;
    case '|': return 48;
    case '?': return 49;
    case '\'': return 50;
    default:  return 36;
    }
}

static UINT32 cur_x = 24, cur_y = 24;
static UINT32 text_color;
static UINT32 text_scale = 4;

static void put_char(char c)
{
    int gi;

    if (c == '\n') {
        cur_x = 24;
        cur_y += 7 * text_scale + 10;
        return;
    }

    gi = glyph_index(c);
    for (int col = 0; col < 5; col++) {
        UINT8 bits = FONT[gi][col];

        for (int row = 0; row < 7; row++) {
            if (!(bits & (1u << row))) continue;
            fb_rect(cur_x + (UINT32)col * text_scale,
                    cur_y + (UINT32)row * text_scale,
                    text_scale, text_scale, text_color);
        }
    }
    cur_x += 6 * text_scale;
}

static void print(const char *s)
{
    while (*s) put_char(*s++);
}

static void print_hex(UINT64 v)
{
    char buf[19];
    int i = 0;

    print("0x");
    for (int shift = 60; shift >= 0; shift -= 4) {
        UINT8 nibble = (UINT8)((v >> shift) & 0xF);
        buf[i++] = (char)(nibble < 10 ? '0' + nibble : 'A' + (nibble - 10));
    }
    buf[i] = 0;
    print(buf);
}

static void print_dec(UINT64 v)
{
    char buf[24];
    int i = 0;

    if (!v) { put_char('0'); return; }
    while (v && i < 23) { buf[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i--) put_char(buf[i]);
}

/* ---------------- our own page tables ---------------- */

static UINT64 pml4[512] __attribute__((aligned(4096)));
static UINT64 pdpt[512] __attribute__((aligned(4096)));
static UINT64 pd[MAX_PD][512] __attribute__((aligned(4096)));
static int    pd_used;

static void map_2m(UINT64 addr)
{
    UINT64 idx = (addr >> 30) & 511;
    UINT64 *table;

    if (!(pdpt[idx] & 1)) {
        if (pd_used >= MAX_PD) return;
        for (int i = 0; i < 512; i++) pd[pd_used][i] = 0;
        pdpt[idx] = (UINT64)(UINTN)pd[pd_used] | 0x3;   /* present, rw */
        pd_used++;
    }

    table = (UINT64 *)(UINTN)(pdpt[idx] & ~0xFFFULL);
    table[(addr >> 21) & 511] = (addr & ~0x1FFFFFULL) | 0x83;  /* present, rw, 2 MiB */
}

static UINT64 paging_init(UINT64 limit)
{
    for (UINT64 a = 0; a < limit; a += 0x200000ULL) map_2m(a);

    pml4[0] = (UINT64)(UINTN)pdpt | 0x3;

    __asm__ __volatile__("mov %0, %%cr3" : : "r"((UINT64)(UINTN)pml4) : "memory");
    return (UINT64)(UINTN)pml4;
}

/* ---------------- our own IDT ---------------- */

typedef struct {
    UINT16 off_lo;
    UINT16 selector;
    UINT8  ist;
    UINT8  attributes;
    UINT16 off_mid;
    UINT32 off_hi;
    UINT32 zero;
} __attribute__((packed)) IDT_GATE;

static IDT_GATE idt[256] __attribute__((aligned(16)));

void kfault(UINT64 vector);
void kmain(BOOT_INFO *info);

extern void isr_div0(void);
extern void isr_gp(void);
extern void isr_default(void);

/* Entry point. The loader calls us with the Microsoft x64 convention (the UEFI
 * application is MS ABI), so the BOOT_INFO pointer arrives in RCX; we reload RSP
 * from it, switch to the SysV convention and jump into C. */
__asm__(
".intel_syntax noprefix\n"
".global _start\n"
"_start:\n"
"    mov rbx, rcx\n"
"    mov rsp, qword ptr [rbx + 8]\n"
"    and rsp, -16\n"
"    mov rdi, rbx\n"
"    call kmain\n"
"1:  hlt\n"
"    jmp 1b\n"
".att_syntax prefix\n"
);

__asm__(
".intel_syntax noprefix\n"
".global isr_div0\n"
"isr_div0:\n"
"    and rsp, -16\n"
"    mov edi, 0\n"
"    call kfault\n"
"    hlt\n"
".global isr_gp\n"
"isr_gp:\n"
"    and rsp, -16\n"
"    mov edi, 13\n"
"    call kfault\n"
"    hlt\n"
".global isr_default\n"
"isr_default:\n"
"    and rsp, -16\n"
"    mov edi, 255\n"
"    call kfault\n"
"    hlt\n"
".att_syntax prefix\n"
);

static UINT16 read_cs(void)
{
    UINT16 cs;

    __asm__ __volatile__("mov %%cs, %0" : "=r"(cs));
    return cs;
}

static void idt_set(int vector, void (*handler)(void))
{
    UINT64 addr = (UINT64)(UINTN)handler;

    idt[vector].off_lo = (UINT16)(addr & 0xFFFF);
    idt[vector].selector = read_cs();
    idt[vector].ist = 0;
    idt[vector].attributes = 0x8E;              /* present, ring 0, interrupt gate */
    idt[vector].off_mid = (UINT16)((addr >> 16) & 0xFFFF);
    idt[vector].off_hi = (UINT32)((addr >> 32) & 0xFFFFFFFF);
    idt[vector].zero = 0;
}

static void idt_init(void)
{
    struct {
        UINT16 limit;
        UINT64 base;
    } __attribute__((packed)) idtr;

    for (int i = 0; i < 256; i++) idt_set(i, isr_default);
    idt_set(0, isr_div0);
    idt_set(13, isr_gp);

    idtr.limit = (UINT16)(sizeof idt - 1);
    idtr.base = (UINT64)(UINTN)idt;
    __asm__ __volatile__("lidt %0" : : "m"(idtr));
}

/* ---------------- kernel main ---------------- */

void kfault(UINT64 vector)
{
    slog("[kernel] exception vector ");
    {
        char v[4];
        v[0] = (char)('0' + (int)(vector / 10));
        v[1] = (char)('0' + (int)(vector % 10));
        v[2] = '\n';
        v[3] = 0;
        slog(vector < 10 ? v + 1 : v);
    }
    text_color = fb_rgb(255, 120, 120);
    print("\nEXCEPTION CAUGHT IN RING 0, VECTOR ");
    print_dec(vector);
    print("\nTHE IDT IS OURS - HALTING\n");
    for (;;) __asm__ __volatile__("hlt");
}

void kmain(BOOT_INFO *info)
{
    UINT64 limit, cr3, cs;

    bi = info;

    serial_init();
    slog("[kernel] entry reached\n");
    slog("[kernel] boot info at ");
    {
        char hex[19];
        UINT64 v = (UINT64)(UINTN)bi;
        int i = 0;
        for (int shift = 60; shift >= 0; shift -= 4) {
            UINT8 nib = (UINT8)((v >> shift) & 0xF);
            hex[i++] = (char)(nib < 10 ? '0' + nib : 'A' + (nib - 10));
        }
        hex[i] = 0;
        slog(hex);
        slog("\n");
    }

    fb_clear(fb_rgb(10, 10, 20));
    slog("[kernel] framebuffer cleared\n");
    text_color = fb_rgb(120, 220, 255);
    text_scale = 6;
    print("PLASMA KERNEL\n");
    slog("[kernel] first text drawn\n");
    text_scale = 4;
    text_color = fb_rgb(200, 200, 220);
    print("RING 0 - NO FIRMWARE SERVICES\n\n");

    /* page tables: identity map everything we still use */
    limit = 4ULL << 30;
    if (bi->fb_base + (UINT64)bi->fb_stride * bi->fb_height * 4 > limit)
        limit = bi->fb_base + (UINT64)bi->fb_stride * bi->fb_height * 4;
    if (bi->stack_top > limit) limit = bi->stack_top;
    if ((UINT64)(UINTN)bi > limit) limit = (UINT64)(UINTN)bi;
    if (bi->kernel_base + bi->kernel_size > limit) limit = bi->kernel_base + bi->kernel_size;
    limit = ALIGN_UP(limit, 1ULL << 30);

    slog("[kernel] building page tables for ");
    cr3 = paging_init(limit);
    cs = read_cs();
    slog("ok, cr3 switched\n");

    text_color = fb_rgb(140, 240, 160);
    print("PAGING   own tables, ");
    print_dec(limit >> 30);
    print(" GiB identity mapped, CR3 = ");
    print_hex(cr3);
    print("\n");

    idt_init();
    slog("[kernel] idt loaded\n");
    print("IDT      256 vectors loaded, CPL = ");
    print_dec(cs & 3);
    print(", CS = ");
    print_hex(cs);
    print("\n\n");

    text_color = fb_rgb(200, 200, 220);
    print("FRAMEBUFFER ");
    print_dec(bi->fb_width);
    print("X");
    print_dec(bi->fb_height);
    print(" AT ");
    print_hex(bi->fb_base);
    print("\n");

    print("KERNEL IMAGE AT ");
    print_hex(bi->kernel_base);
    print(", ");
    print_dec(bi->kernel_size);
    print(" BYTES\n");

    print("MEMORY MAP ");
    print_dec(bi->mmap_size);
    print(" BYTES, ");
    print_dec(bi->mmap_desc_size);
    print(" PER DESCRIPTOR\n");

    print("RSDP ");
    print_hex(bi->rsdp);
    print("\n\n");

    text_color = fb_rgb(255, 220, 120);
    print("NO UEFI. NO BOOTSERVICES. NOW PROVING THE IDT WORKS:\n");
    text_color = fb_rgb(200, 200, 220);
    print("EXECUTING DIV BY ZERO\n");

    /* A C `1 / zero` gets folded away at -O2, so issue the division directly:
     * RCX = 0, RAX = 1 -> #DE, which is vector 0 in our new IDT. */
    slog("[kernel] triggering divide by zero\n");
    __asm__ __volatile__(
        "xor %%rcx, %%rcx\n"
        "mov $1, %%rax\n"
        "xor %%rdx, %%rdx\n"
        "div %%rcx\n"
        : : : "rax", "rcx", "rdx", "cc");

    text_color = fb_rgb(255, 120, 120);
    print("\nIF YOU CAN READ THIS THE IDT DID NOT FIRE\n");
    for (;;) __asm__ __volatile__("hlt");
}
