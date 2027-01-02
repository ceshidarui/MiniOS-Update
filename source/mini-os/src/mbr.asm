bits 16
org 0x7C00

KERNEL_LBA      equ 1
KERNEL_SECTORS  equ 128
; The kernel is linked at 32 MiB: above the low memory Windows Boot Manager
; occupies, yet below the IME tables at 0x900000.  BIOS reads still have to
; land in low memory, so the image is staged at LOAD_LOW and copied up in
; protected mode before the jump.
KERNEL_LOAD     equ 0x02000000
LOAD_LOW        equ 0x10000
SECTOR_FIELD_OFF equ 0x1B0
SECTOR_MAGIC    equ 0xB07C

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    mov [boot_drive], dl
    mov byte [0x7D80], dl

    ; standalone whole-disk MBR: clear any stale partition-mode handoff
    mov dword [0x7E00], 0
    mov dword [0x7E04], 0

    mov ax, 0x0003
    int 0x10
    xor ax, ax
    mov ds, ax
    mov es, ax

    ; Load the sector count patched by the updater (falls back to the
    ; assembled default when the field still holds its build-time value).
    ; Extended INT 13h cannot cross a 64 KiB boundary in one call, so the
    ; image is read in 32 KiB chunks (64 sectors) with a moving segment.
    mov ax, [kernel_sector_field]
    or ax, ax
    jz disk_error
    mov [remaining], ax
    mov dword [total_bytes], 0

    ; Reset the disk controller before using extended INT 13h.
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

    shl ax, 5                   ; count * 512 / 16
    add [dap_segment], ax
    jmp .load_loop

.loaded:

    ; Enable A20 through the fast keyboard-controller port.
    in al, 0x92
    or al, 0x02
    out 0x92, al

    lgdt [gdt_descriptor]

    mov eax, cr0
    or eax, 0x00000001
    mov cr0, eax

    ; Enter protected mode just long enough to relocate the staged image
    ; up to its link address, then jump to it.
    jmp dword 0x08:(0x7C00 + .reloc - $$)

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

align 4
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
    dw LOAD_LOW >> 4
dap_lba:
    dd KERNEL_LBA
    dd 0x00000000

remaining:
    dw 0

align 4
total_bytes:
    dd 0

error_message:
    db 'MBR: disk read error', 0

boot_drive:
    db 0

; Fixed-offset kernel size field, patched by tools/build_image.py and by the
; in-kernel updater.  Layout: 0x1B0 = sector count (u16), 0x1B2 = 0xB07C.
times SECTOR_FIELD_OFF - ($ - $$) db 0
kernel_sector_field:
    dw KERNEL_SECTORS
kernel_sector_magic:
    dw SECTOR_MAGIC

times 446 - ($ - $$) db 0

; Partition table is patched by tools/build_image.py.
times 64 db 0

dw 0xAA55
