; hello.asm -- MiniOS external application demo.
;
; Built with: nasm -f bin -o HELLO.BIN hello.asm
; The image is position dependent: it must be linked at APP_LOAD_ADDR
; (0x340000).  Talk to the kernel with int 0x80; see src/app.h for the
; full system call list.

bits 32
org 0x340000

APP_LOAD_ADDR equ 0x340000
MOS_APP_MAGIC equ 0x334D4F53

SYS_PING        equ 0x00
SYS_WRITE       equ 0x01
SYS_EXIT        equ 0x02
SYS_READ_AT     equ 0x03
SYS_WRITER_OPEN equ 0x05
SYS_WRITER_PUT  equ 0x06
SYS_WRITER_END  equ 0x07

start:
    ; 1. Make sure we really are talking to a MiniOS kernel.
    mov eax, SYS_PING
    int 0x80
    cmp eax, MOS_APP_MAGIC
    je .banner
    mov eax, SYS_WRITE
    mov ebx, badmsg
    mov ecx, badmsg_end - badmsg
    int 0x80
    mov eax, SYS_EXIT
    mov ebx, 1
    int 0x80

.banner:
    mov eax, SYS_WRITE
    mov ebx, banner
    mov ecx, banner_end - banner
    int 0x80

    ; 2. Echo HELLO.TXT straight from the disk.
    mov eax, SYS_READ_AT
    mov ebx, txtname
    xor ecx, ecx
    mov edx, filebuf
    mov esi, 512
    int 0x80
    test eax, eax
    jle .no_file

    mov ecx, eax
    mov eax, SYS_WRITE
    mov ebx, filebuf
    int 0x80
    jmp .write_demo

.no_file:
    mov eax, SYS_WRITE
    mov ebx, nofile
    mov ecx, nofile_end - nofile
    int 0x80

    ; 3. Write a file back through the kernel's FAT12 writer.
.write_demo:
    mov eax, SYS_WRITER_OPEN
    mov ebx, outname
    int 0x80
    test eax, eax
    jnz .done

    mov eax, SYS_WRITER_PUT
    mov ebx, payload
    mov ecx, payload_end - payload
    int 0x80

    mov eax, SYS_WRITER_END
    mov ebx, 1
    int 0x80

    mov eax, SYS_WRITE
    mov ebx, wrote
    mov ecx, wrote_end - wrote
    int 0x80

.done:
    mov eax, SYS_WRITE
    mov ebx, byebye
    mov ecx, byebye_end - byebye
    int 0x80
    mov eax, SYS_EXIT
    xor ebx, ebx
    int 0x80

banner:   db 13,10,'=== HELLO.BIN: external app running in ring 0 ===',13,10,0
banner_end:
badmsg:   db 'HELLO.BIN: no MiniOS kernel behind int 0x80.',13,10
badmsg_end:
nofile:   db 'HELLO.TXT not found; skipping echo.',13,10
nofile_end:
wrote:    db 'wrote OUT.TXT through syscall 0x06/0x07',13,10
wrote_end:
byebye:   db '=== HELLO.BIN: exit(0) ===',13,10
byebye_end:
txtname:  db 'HELLO.TXT',0
outname:  db 'OUT.TXT',0
payload:  db 'Hello from HELLO.BIN via the FAT12 writer.',13,10
payload_end:
filebuf:  times 512 db 0
