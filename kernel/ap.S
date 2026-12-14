/* Application processor trampoline.
 *
 * An AP wakes in real mode at vector<<12 after a SIPI: no page tables, no GDT
 * of ours, no stack. This blob is copied to 0x8000 and walks the AP through
 * 16 -> 32 -> 64-bit mode, then calls the entry point stored in slot 2.
 *
 * It is assembled and linked standalone at base 0x8000, so every address below
 * is a literal: no relocations, and the only things to patch are three slots.
 *
 *   0x8000  16-bit entry: a SIPI always lands on a page boundary, so the code
 *           has to be first. Putting the patch slots here was a bug - the AP
 *           executed the zero bytes instead and wrote all over low memory.
 *   0x8100  32-bit stage
 *   0x8180  64-bit stage
 *   0x8200  slot: CR3 to load
 *   0x8208  slot: stack top
 *   0x8210  slot: 64-bit entry point
 *   0x8220  GDT descriptor
 *   0x8228  GDT
 */
    .intel_syntax noprefix
    .section .text
    .balign 16
    .globl ap_trampoline_start
ap_trampoline_start:
    .code16
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov bx, 0x8218             /* the GDTR descriptor, not the GDT itself */
    lgdt [bx]

    /* 32-bit operands need an explicit 0x66 in 16-bit mode. The assembler
     * dropped it here, so only AX was loaded from CR0 and the upper half of
     * EAX stayed garbage - writing that back to CR0 killed the AP. */
    .byte 0x66, 0x0F, 0x20, 0xC0    /* mov eax, cr0 */
    .byte 0x66, 0x83, 0xC8, 0x01    /* or eax, 1    */
    .byte 0x0F, 0x22, 0xC0          /* mov cr0, eax */

    .byte 0xEA                  /* far jump: 0x08:0x8100 */
    .word 0x8100
    .word 0x0008

    .org 0x100
    .code32
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov fs, ax
    mov gs, ax

    mov eax, cr4
    or eax, 0x20                /* PAE */
    mov cr4, eax

    mov eax, dword ptr [0x8200]
    mov cr3, eax

    mov ecx, 0xC0000080         /* EFER */
    rdmsr
    or eax, 0x100               /* LME */
    wrmsr

    mov eax, cr0
    or eax, 0x80000000          /* PG: compatibility mode */
    mov cr0, eax

    .byte 0xEA                  /* far jump: 0x18:0x8180 */
    .long 0x8180
    .word 0x0018

    .org 0x180
    .code64
    mov rax, qword ptr [0x8208]
    mov rsp, rax
    xor rbp, rbp
    mov rax, qword ptr [0x8210]
    call rax

1:  hlt
    jmp 1b

    .org 0x200
    .quad 0                     /* 0x8200: cr3 */
    .quad 0                     /* 0x8208: stack top */
    .quad 0                     /* 0x8210: entry */
    .word 39                    /* 0x8220: GDT limit */
    .long 0x8220                /* GDT base (after the .balign 8 padding) */
    .balign 8
    .quad 0
    .quad 0x00CF9A000000FFFF    /* 0x08 32-bit code, base 0, limit 4 GiB */
    .quad 0x00CF92000000FFFF    /* 0x10 data */
    .quad 0x00AF9A000000FFFF    /* 0x18 64-bit code (L=1) */
    .quad 0x00AF92000000FFFF    /* 0x20 data */
    .globl ap_trampoline_end
ap_trampoline_end:
