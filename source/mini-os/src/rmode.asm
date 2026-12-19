bits 32

; ---------------------------------------------------------------------------
; One BIOS int 0x10 call from a 32-bit flat-model kernel.
;
; After clearing CR0.PE the CPU treats CS as a real-mode segment (0x08 << 4 =
; 0x80), so the instruction right after would be fetched from the interrupt
; vector table.  The classic way out: hop through a tiny "drop to real mode"
; fragment placed exactly at CS<<4, which far-returns into a blob below 64 KiB
; that runs with segment base 0.
;
;   0x0280  drop-to-real-mode fragment (copied per call)
;   0x4000  register block (see gfx.c)
;   0x4040  continuation IP
;   0x7000  real-mode stack top
;   0x8000  main 16-bit blob (copied per call)
; ---------------------------------------------------------------------------

%define RM_BLOCK 0x4000
%define FRAG_ADDR 0x280
%define BLOB_ADDR 0x8000
%define CONT_IP 0x4040

section .rmode progbits alloc exec nowrite

global vbe_bios_call
extern rm_saved_esp

vbe_bios_call:
    cli
    pushfd
    pushad
    mov [rm_saved_esp], esp

    cld
    mov esi, rm_frag_begin
    mov edi, FRAG_ADDR
    mov ecx, rm_frag_end - rm_frag_begin
    rep movsb

    mov esi, rm_blob_begin
    mov edi, BLOB_ADDR
    mov ecx, rm_blob_end - rm_blob_begin
    rep movsb

    mov eax, rm_cont - rm_blob_begin + BLOB_ADDR
    mov [CONT_IP], ax

    lgdt [rm_gdt_desc]

    push dword 0x28
    push dword BLOB_ADDR - FRAG_ADDR   ; CS 0x28 has base 0x280
    retf

bits 16
rm_blob_begin:
    mov ax, 0x20
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7000
    push word 0x28                  ; jump to CS 0x28, IP 0 => linear 0x280
    push word 0
    retf

rm_frag_begin:
    mov eax, cr0
    and eax, 0xFFFFFFFE
    mov cr0, eax
    push word 0
    push word [CONT_IP]
    retf
rm_frag_end:

rm_cont:
    mov ax, 0
    mov ds, ax
    mov es, ax

    mov eax, [RM_BLOCK + 0]
    mov ebx, [RM_BLOCK + 4]
    mov ecx, [RM_BLOCK + 8]
    mov edx, [RM_BLOCK + 12]
    mov esi, [RM_BLOCK + 16]
    mov edi, [RM_BLOCK + 20]
    mov ebp, [RM_BLOCK + 24]
    mov es, [RM_BLOCK + 28]
    mov ds, [RM_BLOCK + 30]

    int 0x10
    mov byte [0x3103], 'E'

    pushfd
    pop dword [RM_BLOCK + 36]
    mov ax, 0
    mov ds, ax
    mov es, ax
    mov [RM_BLOCK + 0], eax
    mov [RM_BLOCK + 4], ebx
    mov [RM_BLOCK + 8], ecx
    mov [RM_BLOCK + 12], edx
    mov [RM_BLOCK + 16], esi
    mov [RM_BLOCK + 20], edi
    mov [RM_BLOCK + 24], ebp
    mov [RM_BLOCK + 28], es
    mov [RM_BLOCK + 30], ds

    mov byte [0x3104], 'F'
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    push dword 0x08
    push dword pm32_resume
    db 0x66
    retf

rm_blob_end:

align 8
rm_gdt:
    dq 0
    dq 0x00CF9A000000FFFF        ; 0x08 code32 flat
    dq 0x00CF92000000FFFF        ; 0x10 data32 flat
    dq 0x00CF92000000FFFF        ; 0x18 data32 (spare)
    dq 0x000092000000FFFF        ; 0x20 data16 base 0
    dq 0x00009A028000FFFF        ; 0x28 code16 base 0x280
rm_gdt_desc:
    dw rm_gdt_desc - rm_gdt - 1
    dd rm_gdt

bits 32
global pm32_resume
pm32_resume:
    mov byte [0x3105], 'G'
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, [rm_saved_esp]
    popad
    popfd
    mov byte [0x3106], 'H'
    ret
