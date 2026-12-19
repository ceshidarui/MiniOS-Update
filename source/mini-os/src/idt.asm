bits 32

global idt_stub_table
extern trap_handler

%macro ISR_NO_ERROR 1
global isr_%1
isr_%1:
    push dword 0
    push dword %1
    jmp isr_common
%endmacro

%macro ISR_ERROR 1
global isr_%1
isr_%1:
    push dword %1
    jmp isr_common
%endmacro

%assign vector 0
%rep 256
%if vector = 128
; int 0x80 -- the application syscall gate.  It must return normally
; instead of falling into trap_handler.
global isr_128
isr_128:
    jmp isr_syscall
%else
%if vector = 8 || vector = 10 || vector = 11 || vector = 12 || \
    vector = 13 || vector = 14 || vector = 17 || vector = 21 || \
    vector = 30
ISR_ERROR vector
%else
ISR_NO_ERROR vector
%endif
%endif
%assign vector vector + 1
%endrep

isr_common:
    pushad
    mov eax, [esp + 32]
    push eax
    call trap_handler
    add esp, 4
    popad
    add esp, 8
    iret

; Application syscall path.  No error code is pushed by the CPU for int 0x80,
; so the stack frame is just eip/cs/eflags.  syscall_handler() gets a pointer
; to the pushad block and may rewrite the saved eax (offset +28) to return a
; value.  Calling app_leave() from inside the handler abandons this frame
; entirely, which is how an app exits.
extern syscall_handler
isr_syscall:
    pushad
    cld
    push esp
    call syscall_handler
    add esp, 4
    popad
    iret

section .data
align 4
idt_stub_table:
%assign vector 0
%rep 256
    dd isr_%+vector
%assign vector vector + 1
%endrep
