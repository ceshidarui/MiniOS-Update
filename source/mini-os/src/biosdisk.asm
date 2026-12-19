bits 32

; Real-mode BIOS INT 13h disk access for the boot drive.
;
; The kernel runs in flat protected mode.  BIOS legacy USB storage is only
; reachable through INT 13h in real mode, so this routine drops to real mode,
; builds a DAP for one 512-byte sector transferred through the low bounce
; buffer at 0x30000, calls INT 13h, and returns to protected mode.
;
; Request block at 0x4400 (filled by biosdisk.c):
;   +0  drive number (DL)
;   +1  operation: 0 = read, 1 = write, 2 = reset
;   +2  status (written): 0 = success, 1 = BIOS carry set
;   +3  BIOS error code (AH, written)
;   +4  LBA low 32 bits
; DAP built at 0x4500, bounce buffer 0x30000 (segment 0x3000).

%define FRAG_ADDR 0x280
%define CONT_IP   0x4040
%define BLOB_ADDR 0x8000
%define DISK_REQ  0x4400
%define DISK_DAP  0x4500
%define BOUNCE_SEG 0x3000
%define REAL_STACK 0x9000

section .text

global bios_disk_call
global rm_saved_esp

bios_disk_call:
    cli
    pushfd
    pushad
    mov [rm_saved_esp], esp

    ; Save the kernel IDT and temporarily point IDTR at base 0 so that
    ; real-mode vector fetches see the real IVT at physical 0.  On real
    ; hardware IDTR is ignored in real mode, so base 0 is harmless there.
    sidt [rm_saved_idt]
    lidt [zero_idt_desc]

    cld
    mov esi, bd_frag_begin
    mov edi, FRAG_ADDR
    mov ecx, bd_frag_end - bd_frag_begin
    rep movsb

    mov esi, bd_blob_begin
    mov edi, BLOB_ADDR
    mov ecx, bd_blob_end - bd_blob_begin
    rep movsb

    mov eax, bd_cont - bd_blob_begin + BLOB_ADDR
    mov [CONT_IP], eax

    lgdt [bd_gdt_desc]

    push dword 0x38                 ; code16 base 0x280
    push dword 0                    ; IP 0 -> linear 0x280
    retf

bits 16
bd_frag_begin:
    mov eax, cr0
    and eax, 0xFFFFFFFE
    mov cr0, eax
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov esp, REAL_STACK
    push word 0                     ; CS = 0
    push word [CONT_IP]             ; IP = linear of bd_cont
    retf
bd_frag_end:

bd_blob_begin:
bd_cont:
    mov ax, 0
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov esp, REAL_STACK
    cld

    ; DAP: 16 bytes, 1 sector, offset 0, segment 0x3000, LBA from req block.
    mov word [DISK_DAP + 0], 0x0010
    mov word [DISK_DAP + 2], 1
    mov word [DISK_DAP + 4], 0
    mov word [DISK_DAP + 6], BOUNCE_SEG
    mov eax, [DISK_REQ + 4]
    mov [DISK_DAP + 8], eax
    mov dword [DISK_DAP + 12], 0

    mov dl, [DISK_REQ + 0]
    mov al, [DISK_REQ + 1]
    cmp al, 0
    je .read
    cmp al, 1
    je .write
    ; reset
    xor ah, ah
    int 0x13
    jmp .store
.read:
    mov si, DISK_DAP
    mov ah, 0x42
    mov al, 1
    int 0x13
    jmp .store
.write:
    mov si, DISK_DAP
    mov ah, 0x43
    xor al, al
    int 0x13
.store:
    pushf
    push ax
    xor ax, ax
    mov ds, ax
    pop ax
    mov byte [DISK_REQ + 2], 0
    popf
    jnc .ok
    mov byte [DISK_REQ + 2], 1
    mov [DISK_REQ + 3], ah
.ok:
    mov eax, cr0
    or eax, 1
    mov cr0, eax
    jmp dword 0x08:bd_resume
bd_blob_end:

bits 32
bd_resume:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    lidt [rm_saved_idt]
    mov esp, [rm_saved_esp]
    popad
    popfd
    ret

section .data
align 8
bd_gdt:
    dq 0
    ; 0x08 code32 flat, 4 GiB (SeaBIOS layout)
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 0x9A
    db 0xCF
    db 0x00
    ; 0x10 data32 flat, 4 GiB
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 0x92
    db 0xCF
    db 0x00
    ; 0x18 code16 base 0xF0000, limit 64 KiB
    dw 0xFFFF
    dw 0x0000
    db 0x0F
    db 0x9A
    db 0x00
    db 0x00
    ; 0x20 data16 base 0, limit 64 KiB
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 0x92
    db 0x00
    db 0x00
    ; 0x28 code16 base 0xF0000, limit 4 GiB
    dw 0xFFFF
    dw 0x0000
    db 0x0F
    db 0x9A
    db 0x8F
    db 0x00
    ; 0x30 data16 base 0, limit 4 GiB
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 0x92
    db 0x8F
    db 0x00
    ; 0x38 code16 base 0x280, limit 64 KiB (our real-mode fragment)
    dw 0xFFFF
    dw 0x0280
    db 0x00
    db 0x9A
    db 0x00
    db 0x00
bd_gdt_end:

bd_gdt_desc:
    dw bd_gdt_end - bd_gdt - 1
    dd bd_gdt

align 4
zero_idt_desc:
    dw 0x03FF
    dd 0

section .bss
align 4
rm_saved_esp: resd 1
rm_saved_idt: resb 8
