; app.asm -- user application entry/exit trampoline.
;
; An "app" is a flat 32-bit binary (no ELF header) that the kernel loads at
; APP_LOAD_ADDR and calls as a function.  It runs on its own stack so it can
; never smash the kernel stack.  Leaving is done from inside the int 0x80
; handler (function 0x02) which calls app_leave(); that restores the kernel
; stack and returns straight to app_run().

bits 32

section .text

global app_enter
global app_leave

; void app_enter(uint32_t entry, uint32_t stack_top)
app_enter:
    push ebp
    push ebx
    push esi
    push edi

    mov eax, [esp + 20]        ; entry
    mov edx, [esp + 24]        ; stack_top

    ; Remember where the kernel can resume after the app is done.
    mov [app_ctx_esp], esp
    mov [app_ctx_ebp], ebp
    mov [app_ctx_entry], eax
    mov [app_ctx_stack], edx

    ; Switch to the app stack.  ebp is zeroed so a stray backtrace stops here.
    mov esp, edx
    xor ebp, ebp
    call eax

    ; App returned normally (instead of calling exit): restore and report 0.
    mov esp, [app_ctx_esp]
    mov ebp, [app_ctx_ebp]
    pop edi
    pop esi
    pop ebx
    pop ebp
    xor eax, eax
    ret

; void app_leave(uint32_t code)  -- called by syscall_handler(0x02), no return
app_leave:
    mov eax, [esp + 4]         ; exit code
    mov esp, [app_ctx_esp]
    mov ebp, [app_ctx_ebp]
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret

section .data
align 4
global app_ctx_esp
global app_ctx_ebp
global app_ctx_entry
global app_ctx_stack
app_ctx_esp:   dd 0
app_ctx_ebp:   dd 0
app_ctx_entry: dd 0
app_ctx_stack: dd 0