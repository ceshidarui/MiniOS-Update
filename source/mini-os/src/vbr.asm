; MiniOS partition boot record (BIOS/MBR chainload path).
;
; This code lives in bytes 0x3E.. of the FAT16 boot sector at the start of a
; MiniOS partition (the BPB's short jump EB 3C 90 lands at 0x7C3E).  It loads
; the raw kernel stored at the tail of the same partition (partition-relative
; LBA 2095104) using INT 13h extended reads, copies it to 0x02000000, and passes
; the partition's absolute start LBA to the kernel at 0x7E00/0x7E04.
;
; The installer patches the 32-bit partition start LBA at absolute sector
; offset 0x1B4.  The kernel-sector count is at 0x1B0 and magic 0xB07C at
; 0x1B2 (same field layout as the standalone raw-disk MBR).

bits 16
org 0x7C3E

KERNEL_PART_LBA equ 2095104      ; partition-relative LBA (after C: and D:)
KERNEL_SECTORS  equ 128

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    mov [boot_drive], dl
    mov byte [0x7D80], dl

    ; pass partition base to the 32-bit kernel
    mov eax, [part_base_field]
    mov [0x7E00], eax
    mov dword [0x7E04], 0x54524150      ; "PART"

    mov ax, 0x0003
    int 0x10
    xor ax, ax
    mov ds, ax
    mov es, ax

    ; first absolute LBA = partition base + KERNEL_PART_LBA
    mov eax, [part_base_field]
    add eax, KERNEL_PART_LBA
    mov [dap_lba], eax
    mov dword [dap_lba + 4], 0

    mov ax, [kernel_sector_field]
    or ax, ax
    jz disk_error
    mov [remaining], ax
    mov dword [total_bytes], 0

    mov ah, 0x00
    mov dl, [boot_drive]
    int 0x13

.load_loop:
    mov ax, [remaining]
    or ax, ax
    jz .loaded
    cmp ax, 64
    jbe .count_ok
    mov ax, 64
.count_ok:
    mov [dap_count], ax

    mov si, disk_address_packet
    mov ah, 0x42
    mov dl, [boot_drive]
    int 0x13
    jc disk_error

    mov ax, [dap_count]
    sub [remaining], ax

    movzx eax, ax
    shl eax, 9
    add [total_bytes], eax

    movzx eax, word [dap_count]
    add dword [dap_lba], eax

    shl ax, 5
    add [dap_segment], ax
    jmp .load_loop

.loaded:
    in al, 0x92
    or al, 0x02
    out 0x92, al

    lgdt [gdt_descriptor]

    mov eax, cr0
    or eax, 0x00000001
    mov cr0, eax

    jmp dword 0x08:.reloc

bits 32
.reloc:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    cld
    mov esi, LOAD_LOW
    mov edi, KERNEL_LOAD
    mov ecx, [total_bytes]
    shr ecx, 2
    rep movsd
    mov eax, KERNEL_LOAD
    jmp eax
bits 16

disk_error:
    mov si, error_message
    call print_string
.hang:
    hlt
    jmp .hang

print_string:
    lodsb
    or al, al
    jz .done
    mov ah, 0x0E
    mov bh, 0x00
    mov bl, 0x07
    int 0x10
    jmp print_string
.done:
    ret

align 2
gdt:
    dq 0x0000000000000000
    dq 0x00CF9A000000FFFF
    dq 0x00CF92000000FFFF

gdt_descriptor:
    dw gdt_descriptor - gdt - 1
    dd gdt

disk_address_packet:
    db 0x10
    db 0x00
dap_count:
    dw 0
dap_offset:
    dw 0x0000
dap_segment:
    dw 0x10000 >> 4
dap_lba:
    dd 0
    dd 0x00000000

remaining:
    dw 0

align 2
total_bytes:
    dd 0

error_message:
    db 'MiniOS VBR: disk read error', 0

boot_drive:
    db 0

KERNEL_LOAD equ 0x02000000
LOAD_LOW    equ 0x10000

; Metadata at fixed absolute sector offsets 0x1B0..0x1BB.
times (0x1B0 - 0x3E) - ($ - $$) db 0
kernel_sector_field:
    dw KERNEL_SECTORS
kernel_sector_magic:
    dw 0xB07C
part_base_field:
    dd 0
part_magic_field:
    dd 0x54524150
