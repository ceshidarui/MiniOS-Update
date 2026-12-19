bits 32

global _start
extern kmain
extern __bss_start
extern __bss_end

section .entry progbits alloc exec nowrite
_start:
    cli

    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Zero .bss: the bootloader only copies the PROGBITS part of the
    ; kernel, and unlike QEMU, real PCs / Hyper-V do not guarantee fresh
    ; RAM is zero.
    cld
    mov edi, __bss_start
    mov ecx, __bss_end
    sub ecx, edi
    xor eax, eax
    rep stosb

    mov esp, stack_top
    call kmain

.halt:
    hlt
    jmp .halt

section .bss
align 16
stack_bottom:
    resb 32768
stack_top:
