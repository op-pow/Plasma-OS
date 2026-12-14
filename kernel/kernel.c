/* PlasmaOS kernel - our own code in ring 0, no firmware services.
 *
 * The UEFI application has already called ExitBootServices by the time _start
 * runs: every firmware call from here on would be illegal. So this file is
 * self-contained: own stack, own page tables, own IDT, own interrupt
 * controllers, own keyboard driver, own allocator, own font.
 */
#include "bootinfo.h"

#define ALIGN_UP(x, a)  (((x) + ((UINT64)(a) - 1)) & ~((UINT64)(a) - 1))
#define MAX_PD          64          /* 64 GiB of 2 MiB pages */
#define COM1            0x3F8
#define MARGIN          40
#define CONSOLE_Y       320

static BOOT_INFO *bi;

/* ---------------- port I/O ---------------- */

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

/* ---------------- serial: the debug channel after firmware is gone ---------------- */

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

static void serial_putc(char c)
{
    while (!(inb(COM1 + 5) & 0x20)) { }
    outb(COM1, (UINT8)c);
}

static void slog(const char *s)
{
    while (*s) serial_putc(*s++);
}

static void slog_dec(UINT64 v)
{
    char buf[24];
    int i = 0;

    if (!v) { serial_putc('0'); return; }
    while (v && i < 23) { buf[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i--) serial_putc(buf[i]);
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
    { 0x20, 0x50, 0x48, 0x44, 0x20 }, /* ! */
    { 0x42, 0x25, 0x18, 0x25, 0x42 }, /* * */
};

#define GLYPH_COUNT ((int)(sizeof FONT / sizeof FONT[0]))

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
    case ';': return 39;
    case '/': return 40;
    case '\\': return 40;
    case '>': return 41;
    case '<': return 42;
    case '=': return 43;
    case '(': return 44;
    case '[': return 44;
    case ')': return 45;
    case ']': return 45;
    case '+': return 46;
    case '%': return 47;
    case '|': return 48;
    case '?': return 49;
    case '\'': return 50;
    case '!': return 51;
    case '*': return 52;
    default:  return 36;
    }
}

static UINT32 cur_x = MARGIN, cur_y = 24;
static UINT32 text_color;
static UINT32 text_scale = 4;

static void put_char(char c)
{
    int gi = glyph_index(c);

    if (gi < 0 || gi >= GLYPH_COUNT) gi = 36;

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
    while (*s) {
        if (*s == '\n') {
            cur_x = MARGIN;
            cur_y += 7 * text_scale + 10;
        } else {
            put_char(*s);
        }
        s++;
    }
}

static void print_dec(UINT64 v)
{
    char buf[24];
    int i = 0;

    if (!v) { put_char('0'); return; }
    while (v && i < 23) { buf[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i--) put_char(buf[i]);
}

static void print_dec_pad(UINT64 v, int width)
{
    char buf[24];
    int i = 0;

    while (v && i < 23) { buf[i++] = (char)('0' + (v % 10)); v /= 10; }
    for (int k = i; k < width; k++) put_char('0');
    while (i--) put_char(buf[i]);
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
        pdpt[idx] = (UINT64)(UINTN)pd[pd_used] | 0x3;
        pd_used++;
    }

    table = (UINT64 *)(UINTN)(pdpt[idx] & ~0xFFFULL);
    table[(addr >> 21) & 511] = (addr & ~0x1FFFFFULL) | 0x83;
}

static UINT64 paging_init(UINT64 limit)
{
    for (UINT64 a = 0; a < limit; a += 0x200000ULL) map_2m(a);

    pml4[0] = (UINT64)(UINTN)pdpt | 0x3;
    __asm__ __volatile__("mov %0, %%cr3" : : "r"((UINT64)(UINTN)pml4) : "memory");
    return (UINT64)(UINTN)pml4;
}

/* ---------------- our own IDT + interrupt stubs ---------------- */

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
void timer_irq(void);
void keyboard_irq(void);

extern void isr_div0(void);
extern void isr_gp(void);
extern void isr_default(void);
extern void irq0_stub(void);
extern void irq1_stub(void);

/* Entry point. The loader calls us with the Microsoft x64 convention (the UEFI
 * application is MS ABI), so the boot info arrives in RCX; reload RSP from it,
 * switch to the SysV convention and jump into C. */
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

/* Exception trampolines: report and halt, never return. */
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
/* IRQ trampolines: these DO return, so every register has to survive. */
".global irq0_stub\n"
"irq0_stub:\n"
"    push rax\n push rcx\n push rdx\n push rbx\n push rbp\n push rsi\n push rdi\n"
"    push r8\n  push r9\n  push r10\n push r11\n push r12\n push r13\n push r14\n push r15\n"
"    mov rbp, rsp\n"
"    and rsp, -16\n"
"    call timer_irq\n"
"    mov rsp, rbp\n"
"    pop r15\n pop r14\n pop r13\n pop r12\n pop r11\n pop r10\n pop r9\n pop r8\n"
"    pop rdi\n pop rsi\n pop rbp\n pop rbx\n pop rdx\n pop rcx\n pop rax\n"
"    iretq\n"
".global irq1_stub\n"
"irq1_stub:\n"
"    push rax\n push rcx\n push rdx\n push rbx\n push rbp\n push rsi\n push rdi\n"
"    push r8\n  push r9\n  push r10\n push r11\n push r12\n push r13\n push r14\n push r15\n"
"    mov rbp, rsp\n"
"    and rsp, -16\n"
"    call keyboard_irq\n"
"    mov rsp, rbp\n"
"    pop r15\n pop r14\n pop r13\n pop r12\n pop r11\n pop r10\n pop r9\n pop r8\n"
"    pop rdi\n pop rsi\n pop rbp\n pop rbx\n pop rdx\n pop rcx\n pop rax\n"
"    iretq\n"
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
    idt_set(0x20, irq0_stub);       /* PIC master: PIT */
    idt_set(0x21, irq1_stub);       /* PIC master: keyboard */

    idtr.limit = (UINT16)(sizeof idt - 1);
    idtr.base = (UINT64)(UINTN)idt;
    __asm__ __volatile__("lidt %0" : : "m"(idtr));
}

/* ---------------- 8259 PIC + 8254 PIT ---------------- */

static void pic_init(void)
{
    outb(0x20, 0x11);      /* ICW1: init, expect ICW4 */
    outb(0xA0, 0x11);
    outb(0x21, 0x20);      /* ICW2: master vectors start at 0x20 */
    outb(0xA1, 0x28);      /*       slave vectors start at 0x28 */
    outb(0x21, 0x04);      /* ICW3: slave cascaded on IRQ2 */
    outb(0xA1, 0x02);
    outb(0x21, 0x01);      /* ICW4: 8086 mode */
    outb(0xA1, 0x01);
    outb(0x21, 0xFC);      /* mask all but IRQ0 (timer) and IRQ1 (keyboard) */
    outb(0xA1, 0xFF);
}

static void pit_init(void)
{
    UINT32 divisor = 1193182u / 100u;    /* 100 Hz */

    outb(0x43, 0x34);                    /* channel 0, lo/hi, mode 2 */
    outb(0x40, (UINT8)(divisor & 0xFF));
    outb(0x40, (UINT8)(divisor >> 8));
}

/* ---------------- screen state ---------------- */

static volatile UINT64 ticks;
static volatile UINT64 irq1_count;
static int timer_logged;
static int shift_down, ctrl_down;

static UINT64 heap_next, heap_end, heap_pages_total, heap_pages_used;

static void status_redraw(void)
{
    UINT32 save_x = cur_x, save_y = cur_y, save_c = text_color, save_s = text_scale;

    cur_x = MARGIN;
    cur_y = 170;
    text_scale = 2;
    text_color = fb_rgb(140, 240, 160);
    fb_rect(0, 160, bi->fb_width, 64, fb_rgb(10, 10, 20));

    print("TICKS ");
    print_dec_pad(ticks, 6);
    print("  UPTIME ");
    print_dec(ticks / 100);
    print(".");
    print_dec_pad(ticks % 100, 2);
    print("S  HEAP ");
    print_dec(heap_pages_total / 256);
    print(" MB");
    print("  USED ");
    print_dec(heap_pages_used);
    print("P  IRQ0 ");
    print_dec_pad(ticks, 6);
    print("  IRQ1 ");
    print_dec_pad(irq1_count, 4);

    cur_x = save_x;
    cur_y = save_y;
    text_color = save_c;
    text_scale = save_s;
}

/* ---------------- console area ---------------- */

static void console_clear(void)
{
    fb_rect(0, CONSOLE_Y - 16, bi->fb_width, bi->fb_height - CONSOLE_Y + 16,
            fb_rgb(10, 10, 20));
    cur_x = MARGIN;
    cur_y = CONSOLE_Y;
}

static void console_putc(char c)
{
    if (c == '\n') {
        cur_x = MARGIN;
        cur_y += 7 * text_scale + 12;
        if (cur_y > bi->fb_height - 150) console_clear();
        return;
    }
    if (c == 8) {
        if (cur_x > MARGIN) {
            cur_x -= 6 * text_scale;
            fb_rect(cur_x, cur_y, 6 * text_scale, 7 * text_scale, fb_rgb(10, 10, 20));
        }
        return;
    }
    put_char(c);
}

static char typed[120];
static int  typed_len;

/* ---------------- bump allocator over the firmware memory map ---------------- */

typedef struct {
    UINT32 type;
    UINT32 pad;
    UINT64 phys;
    UINT64 virt;
    UINT64 pages;
    UINT64 attr;
} MMAP_DESC;

static void heap_init(void)
{
    UINT8 *base = (UINT8 *)(UINTN)bi->mmap;
    UINT64 count = bi->mmap_size / bi->mmap_desc_size;
    UINT64 best_start = 0, best_pages = 0;

    for (UINT64 i = 0; i < count; i++) {
        MMAP_DESC *d = (MMAP_DESC *)(base + i * bi->mmap_desc_size);

        if (d->type == 7 && d->pages > best_pages) {   /* EfiConventionalMemory */
            best_pages = d->pages;
            best_start = d->phys;
        }
    }

    heap_next = ALIGN_UP(best_start, 4096);
    heap_end = best_start + best_pages * 4096;
    heap_pages_total = (heap_end - heap_next) / 4096;
    heap_pages_used = 0;

    slog("[kernel] heap ");
    slog_dec(heap_pages_total / 256);
    slog(" MB\n");
}

static void *kmalloc_pages(UINT64 pages)
{
    UINT64 bytes = pages * 4096;
    UINT8 *p;

    if (heap_next + bytes > heap_end) return 0;

    p = (UINT8 *)(UINTN)heap_next;
    heap_next += bytes;
    heap_pages_used += pages;
    for (UINT64 i = 0; i < bytes; i++) p[i] = 0;
    return p;
}

/* ---------------- handlers ---------------- */

void kfault(UINT64 vector)
{
    slog("[kernel] exception vector ");
    serial_putc((char)('0' + (int)(vector / 10)));
    serial_putc((char)('0' + (int)(vector % 10)));
    slog(" caught by our handler\n");

    fb_rect(0, bi->fb_height - 120, bi->fb_width, 120, fb_rgb(40, 0, 0));
    text_color = fb_rgb(255, 140, 140);
    cur_x = MARGIN;
    cur_y = bi->fb_height - 96;
    text_scale = 3;
    print("EXCEPTION ");
    print_dec(vector);
    print(" CAUGHT IN RING 0 - HALTED");

    for (;;) __asm__ __volatile__("hlt");
}

void timer_irq(void)
{
    ticks++;
    outb(0x20, 0x20);                       /* EOI */

    if (!timer_logged && ticks >= 100) {
        timer_logged = 1;
        slog("[kernel] timer running (100 hz)\n");
    }
    if ((ticks % 10) == 0) status_redraw();
}

/* scancode set 1 */
static const char KBD_MAP[128] = {
    [0x02]='1',[0x03]='2',[0x04]='3',[0x05]='4',[0x06]='5',[0x07]='6',
    [0x08]='7',[0x09]='8',[0x0A]='9',[0x0B]='0',[0x0C]='-',[0x0D]='=',
    [0x10]='q',[0x11]='w',[0x12]='e',[0x13]='r',[0x14]='t',[0x15]='y',
    [0x16]='u',[0x17]='i',[0x18]='o',[0x19]='p',[0x1A]='[',[0x1B]=']',
    [0x1C]='\n',
    [0x1E]='a',[0x1F]='s',[0x20]='d',[0x21]='f',[0x22]='g',[0x23]='h',
    [0x24]='j',[0x25]='k',[0x26]='l',[0x27]=';',[0x28]='\'',[0x29]='`',
    [0x2B]='\\',
    [0x2C]='z',[0x2D]='x',[0x2E]='c',[0x2F]='v',[0x30]='b',[0x31]='n',
    [0x32]='m',[0x33]=',',[0x34]='.',[0x35]='/',
    [0x39]=' ',
};

static const char KBD_SHIFT[128] = {
    [0x02]='!',[0x03]='@',[0x04]='#',[0x05]='$',[0x06]='%',[0x07]='^',
    [0x08]='&',[0x09]='*',[0x0A]='(',[0x0B]=')',[0x0C]='_',[0x0D]='+',
    [0x1A]='{',[0x1B]='}',[0x27]=':',[0x28]='"',[0x29]='~',[0x2B]='|',
    [0x33]='<',[0x34]='>',[0x35]='?',
};

void keyboard_irq(void)
{
    UINT8 sc = inb(0x60);
    char c;

    irq1_count++;
    outb(0x20, 0x20);                       /* EOI */

    if (sc == 0x2A || sc == 0x36) { shift_down = 1; return; }
    if (sc == 0xAA || sc == 0xB6) { shift_down = 0; return; }
    if (sc == 0x1D) { ctrl_down = 1; return; }
    if (sc == 0x9D) { ctrl_down = 0; return; }
    if (sc & 0x80) return;                  /* key release */

    if (sc == 0x01) {                       /* ESC halts */
        slog("[kernel] halted by ESC\n");
        fb_rect(0, bi->fb_height - 90, bi->fb_width, 90, fb_rgb(50, 40, 0));
        text_color = fb_rgb(255, 210, 130);
        cur_x = MARGIN;
        cur_y = bi->fb_height - 70;
        text_scale = 3;
        print("HALTED BY ESC - POWER CYCLE TO RESTART");
        for (;;) __asm__ __volatile__("hlt");
    }

    c = shift_down ? KBD_SHIFT[sc] : KBD_MAP[sc];

    if (ctrl_down && (c == 'r' || c == 'R')) {
        slog("[kernel] ctrl+r reboot\n");
        outb(0x64, 0xFE);                   /* keyboard controller reset */
        for (;;) __asm__ __volatile__("hlt");
    }

    if (sc == 0x20 && ctrl_down) {          /* ctrl+D: prove the IDT again */
        slog("[kernel] ctrl+d -> divide by zero\n");
        __asm__ __volatile__(
            "xor %%rcx, %%rcx\n"
            "mov $1, %%rax\n"
            "xor %%rdx, %%rdx\n"
            "div %%rcx\n"
            : : : "rax", "rcx", "rdx", "cc");
    }

    if (shift_down && c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (!c) return;

    if (c == '\n') {
        if (typed_len > 0) {
            typed[typed_len] = 0;
            slog("[typed] ");
            slog(typed);
            slog("\n");
            typed_len = 0;
        }
    } else if (typed_len < (int)sizeof typed - 1) {
        typed[typed_len++] = c;
    }

    console_putc(c);
}

/* ---------------- kernel main ---------------- */

void kmain(BOOT_INFO *info)
{
    UINT64 limit, cr3, cs;
    void *probe;

    bi = info;

    serial_init();
    slog("[kernel] entry reached\n");

    fb_clear(fb_rgb(10, 10, 20));

    text_color = fb_rgb(120, 220, 255);
    cur_x = MARGIN;
    cur_y = 30;
    text_scale = 6;
    print("PLASMA KERNEL\n");
    text_scale = 3;
    text_color = fb_rgb(150, 150, 180);
    print("RING 0 - NO FIRMWARE SERVICES\n");

    /* page tables */
    limit = 4ULL << 30;
    if (bi->fb_base + (UINT64)bi->fb_stride * bi->fb_height * 4 > limit)
        limit = bi->fb_base + (UINT64)bi->fb_stride * bi->fb_height * 4;
    if (bi->stack_top > limit) limit = bi->stack_top;
    if ((UINT64)(UINTN)bi > limit) limit = (UINT64)(UINTN)bi;
    if (bi->kernel_base + bi->kernel_size > limit) limit = bi->kernel_base + bi->kernel_size;
    limit = ALIGN_UP(limit, 1ULL << 30);

    cr3 = paging_init(limit);
    cs = read_cs();
    slog("[kernel] cr3 switched\n");

    /* allocator over the firmware memory map */
    heap_init();

    /* interrupts */
    idt_init();
    pic_init();
    pit_init();
    slog("[kernel] pic and pit programmed\n");

    /* state block */
    text_color = fb_rgb(140, 240, 160);
    cur_x = MARGIN;
    cur_y = 110;
    text_scale = 2;
    print("PAGING ");
    print_dec(limit >> 30);
    print(" GIB IDENTITY MAPPED   CR3 ");
    print_hex(cr3);
    print("   CPL ");
    print_dec(cs & 3);
    print("\nHEAP AT ");
    print_hex(heap_next);
    print("   RSDP ");
    print_hex(bi->rsdp);

    probe = kmalloc_pages(4);
    if (probe) {
        UINT8 *q = (UINT8 *)probe;
        int clean = 1;

        for (int i = 0; i < 16 * 1024; i++) if (q[i]) { clean = 0; break; }
        q[0] = 0xAB;
        slog("[kernel] allocated 4 pages, zeroed=");
        serial_putc(clean ? '1' : '0');
        slog("\n");
        print("\nALLOC 4 PAGES AT ");
        print_hex((UINT64)(UINTN)probe);
        print(clean ? " - ZEROED" : " - DIRTY");
    }

    status_redraw();

    text_color = fb_rgb(200, 200, 220);
    cur_x = MARGIN;
    cur_y = 250;
    text_scale = 3;
    print("INTERRUPTS ON - TYPE SOMETHING\n");

    text_color = fb_rgb(110, 110, 140);
    cur_x = MARGIN;
    cur_y = 288;
    text_scale = 2;
    print("ESC HALT   CTRL+R REBOOT   CTRL+D FAULT DEMO");

    console_clear();
    text_color = fb_rgb(235, 235, 245);
    text_scale = 3;

    __asm__ __volatile__("sti");
    slog("[kernel] interrupts enabled\n");

    for (;;) __asm__ __volatile__("hlt");
}
