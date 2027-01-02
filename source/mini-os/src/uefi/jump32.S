/* Leave UEFI long mode and enter the 32-bit MiniOS kernel at 0x02000000. */
.section .text
.code64
.globl uefi_drop_to_32
uefi_drop_to_32:
    cli
    movl %ecx, %edi
    movl %edx, %esi
    lgdt gdt_desc(%rip)
    lea compat32(%rip), %rax
    pushq $0x08
    pushq %rax
    lretq

.code32
compat32:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    movl %cr0, %eax
    andl $0x7FFFFFFF, %eax
    movl %eax, %cr0
    movl $0x55454649, 0x7D00
    movl %edi, 0x7D04
    movl %esi, 0x7E00
    testl %esi, %esi
    jz 1f
    movl $0x54524150, 0x7E04
    jmp 2f
1:
    movl $0, 0x7E04
2:
    movb $0xFF, 0x7D80
    movl $0x90000, %esp
    xorl %ebx, %ebx
    movl $0x02000000, %eax
    jmp *%eax

.section .data
.align 8
gdt:
    .quad 0x0000000000000000
    .quad 0x00CF9A000000FFFF   /* 0x08: flat 32-bit code */
    .quad 0x00CF92000000FFFF   /* 0x10: flat 32-bit data */
gdt_end:
gdt_desc:
    .word gdt_end - gdt - 1
    .quad gdt
