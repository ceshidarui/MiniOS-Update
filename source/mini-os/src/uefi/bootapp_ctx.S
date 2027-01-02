/* Windows Boot Application execution-context restore helpers (x64).
 *
 * Boot Manager enters a boot application in its own "application context":
 * a private CR3 plus its own GDTR/IDTR/LDTR and segment selectors.  Firmware
 * services must be called after restoring the saved firmware context from the
 * BL_FIRMWARE_DESCRIPTOR (Windows 8+/10 descriptor version 2 and later).
 *
 * These helpers mirror the reference efiloader implementation (a1ive).
 */
.intel_syntax noprefix
.section .text
.code64

/* void bootapp_restore_firmware_context(const void *processor_state)
 * rcx = BL_FIRMWARE_PROCESSOR_STATE_X64 pointer:
 *   +0x00 UINT64 Cr3
 *   +0x08 10-byte GDTR
 *   +0x12 10-byte IDTR
 *   +0x1c UINT16 LDTR
 *   +0x1e UINT16 CS
 *   +0x20 UINT16 DS
 *   +0x22 UINT16 ES
 *   +0x24 UINT16 FS
 *   +0x26 UINT16 GS
 *   +0x28 UINT16 SS
 */
.globl bootapp_restore_firmware_context
bootapp_restore_firmware_context:
    cli
    mov     rax, qword ptr [rcx]
    mov     cr3, rax
    lea     rdx, [rcx + 8]
    lgdt    [rdx]
    lidt    [rdx + 10]
    lldt    word ptr [rdx + 20]
    movzx   eax, word ptr [rdx + 22]
    lea     r8, [rip + .Lfw_after_cs]
    push    rax
    push    r8
    .byte   0x48, 0xcb                 /* retfq */
.Lfw_after_cs:
    mov     ax, word ptr [rdx + 24]
    mov     ds, ax
    mov     ax, word ptr [rdx + 26]
    mov     es, ax
    mov     ax, word ptr [rdx + 30]
    mov     gs, ax
    mov     ax, word ptr [rdx + 28]
    mov     fs, ax
    mov     ax, word ptr [rdx + 32]
    mov     ss, ax
    sti
    ret
.size bootapp_restore_firmware_context, . - bootapp_restore_firmware_context

/* void bootapp_restore_application_context(const BOOTAPP_APP_CONTEXT *ctx)
 * Same layout as the processor state above (Cr3, GDTR, IDTR, LDTR, CS, DS,
 * ES, FS, GS, SS), followed by UINT64 RFLAGS at +0x2a.
 */
.globl bootapp_restore_application_context
bootapp_restore_application_context:
    cli
    mov     rax, qword ptr [rcx]
    mov     cr3, rax
    lea     rdx, [rcx + 8]
    lgdt    [rdx]
    lidt    [rdx + 10]
    lldt    word ptr [rdx + 20]
    movzx   eax, word ptr [rdx + 22]
    lea     r8, [rip + .Lapp_after_cs]
    push    rax
    push    r8
    .byte   0x48, 0xcb                 /* retfq */
.Lapp_after_cs:
    mov     ax, word ptr [rdx + 24]
    mov     ds, ax
    mov     ax, word ptr [rdx + 26]
    mov     es, ax
    mov     ax, word ptr [rdx + 30]
    mov     gs, ax
    mov     ax, word ptr [rdx + 28]
    mov     fs, ax
    mov     ax, word ptr [rdx + 32]
    mov     ss, ax
    push    qword ptr [rcx + 42]
    popfq
    ret
.size bootapp_restore_application_context, . - bootapp_restore_application_context

.section .note.GNU-stack,"",@progbits
