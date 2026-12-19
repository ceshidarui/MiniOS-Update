; info.asm -- MiniOS external application: inspect the running system.
; nasm -f bin -o INFO.BIN info.asm

bits 32
org 0x340000

MOS_APP_MAGIC equ 0x334D4F53
SYS_PING      equ 0x00
SYS_WRITE     equ 0x01
SYS_EXIT      equ 0x02
SYS_SIZE      equ 0x04
SYS_SLEEP     equ 0x0E

start:
    mov eax, SYS_PING
    int 0x80
    cmp eax, MOS_APP_MAGIC
    je .go
    mov eax, SYS_WRITE
    mov ebx, bad
    mov ecx, bad_end - bad
    int 0x80
    mov eax, SYS_EXIT
    mov ebx, 2
    int 0x80

.go:
    mov eax, SYS_WRITE
    mov ebx, title
    mov ecx, title_end - title
    int 0x80

    ; HELLO.C size
    mov eax, SYS_SIZE
    mov ebx, cname
    int 0x80
    test eax, eax
    js .missing
    call print_int
    jmp .next

.missing:
    mov eax, SYS_WRITE
    mov ebx, dash
    mov ecx, 1
    int 0x80

.next:
    mov eax, SYS_WRITE
    mov ebx, tail
    mov ecx, tail_end - tail
    int 0x80

    ; HELLO.TXT size
    mov eax, SYS_SIZE
    mov ebx, tname
    int 0x80
    test eax, eax
    js .missing2
    call print_int
    jmp .next2

.missing2:
    mov eax, SYS_WRITE
    mov ebx, dash
    mov ecx, 1
    int 0x80

.next2:
    mov eax, SYS_WRITE
    mov ebx, tail2
    mov ecx, tail2_end - tail2
    int 0x80

    mov eax, SYS_SLEEP
    mov ebx, 200
    int 0x80

    mov eax, SYS_WRITE
    mov ebx, done
    mov ecx, done_end - done
    int 0x80
    mov eax, SYS_EXIT
    xor ebx, ebx
    int 0x80

; print the signed int in eax in decimal
print_int:
    push ebx
    push ecx
    push edx
    push edi
    mov edi, ibuf_end
    xor ecx, ecx
    test eax, eax
    jns .loop
    neg eax
    mov ecx, 1
.loop:
    xor edx, edx
    mov ebx, 10
    div ebx
    add dl, '0'
    dec edi
    mov [edi], dl
    test eax, eax
    jnz .loop
    test ecx, ecx
    jz .emit
    dec edi
    mov byte [edi], '-'
.emit:
    mov eax, SYS_WRITE
    mov ebx, edi
    mov ecx, ibuf_end
    sub ecx, edi
    int 0x80
    pop edi
    pop edx
    pop ecx
    pop ebx
    ret

title:   db 13,10,'=== INFO.BIN: system probe ===',13,10,'HELLO.C size = '
title_end:
cname:   db 'HELLO.C',0
tname:   db 'HELLO.TXT',0
tail:    db ' bytes',13,10,'HELLO.TXT size = '
tail_end:
tail2:   db ' bytes',13,10
tail2_end:
dash:    db '-'
done:    db '=== INFO.BIN: done ===',13,10
done_end:
bad:     db 'INFO.BIN: no kernel behind int 0x80.',13,10
bad_end:
ibuf:    times 16 db 0
ibuf_end:
