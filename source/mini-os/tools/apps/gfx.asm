; gfx.asm -- MiniOS external application: VBE graphics demo.
; nasm -f bin -o GFX.BIN gfx.asm

bits 32
org 0x340000

MOS_APP_MAGIC equ 0x334D4F53
SYS_PING      equ 0x00
SYS_WRITE     equ 0x01
SYS_EXIT      equ 0x02
SYS_GFX_MODE  equ 0x0A
SYS_GFX_PIXEL equ 0x0B
SYS_GFX_CLEAR equ 0x0C
SYS_GFX_TEXT  equ 0x0D
SYS_SLEEP     equ 0x0E

WIDTH  equ 640
HEIGHT equ 480

start:
    mov eax, SYS_PING
    int 0x80
    cmp eax, MOS_APP_MAGIC
    je .go
    mov eax, SYS_EXIT
    mov ebx, 3
    int 0x80

.go:
    mov eax, SYS_GFX_MODE
    mov ebx, WIDTH
    mov ecx, HEIGHT
    int 0x80
    test eax, eax
    js .fail

    mov eax, SYS_GFX_CLEAR
    xor ebx, ebx
    int 0x80

    ; Eight colour bands, then a white grid on top.
    xor edi, edi                 ; y
.rows:
    xor esi, esi                 ; x
    mov edx, edi
    shr edx, 5                   ; band = y / 32
    and edx, 7
    shl edx, 20                  ; red ramp
    add edx, 0x00204080
.cols:
    mov eax, SYS_GFX_PIXEL
    mov ebx, esi
    mov ecx, edi
    int 0x80
    inc esi
    cmp esi, WIDTH
    jb .cols
    inc edi
    cmp edi, HEIGHT
    jb .rows

    ; white cross
    xor esi, esi
.cross_h:
    mov eax, SYS_GFX_PIXEL
    mov ebx, esi
    mov ecx, HEIGHT / 2
    mov edx, 0x00FFFFFF
    int 0x80
    inc esi
    cmp esi, WIDTH
    jb .cross_h

    xor esi, esi
.cross_v:
    mov eax, SYS_GFX_PIXEL
    mov ebx, WIDTH / 2
    mov ecx, esi
    mov edx, 0x00FFFFFF
    int 0x80
    inc esi
    cmp esi, HEIGHT
    jb .cross_v

    mov eax, SYS_SLEEP
    mov ebx, 2500
    int 0x80

    mov eax, SYS_GFX_TEXT
    int 0x80

    mov eax, SYS_WRITE
    mov ebx, okmsg
    mov ecx, okmsg_end - okmsg
    int 0x80
    mov eax, SYS_EXIT
    xor ebx, ebx
    int 0x80

.fail:
    mov eax, SYS_WRITE
    mov ebx, failmsg
    mov ecx, failmsg_end - failmsg
    int 0x80
    mov eax, SYS_EXIT
    mov ebx, 4
    int 0x80

okmsg:   db '=== GFX.BIN: VBE mode restored to text ===',13,10
okmsg_end:
failmsg: db 'GFX.BIN: no VBE available on this machine.',13,10
failmsg_end:
