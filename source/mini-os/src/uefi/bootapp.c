/* Windows Boot Application wrapper for the MiniOS UEFI loader.
 *
 * Windows Boot Manager does not start a boot application like a normal UEFI
 * image: the entry point receives a BOOT_APPLICATION_PARAMETER_BLOCK pointer
 * in RCX and runs in Boot Manager's "application context" (private CR3,
 * private GDTR/IDTR/segments, interrupts disabled).  Calling firmware
 * services there, or even just enabling interrupts, crashes the machine.
 *
 * For firmware descriptor v2/v3 we restore the complete saved firmware
 * processor state (CR3, GDTR, IDTR, LDTR, CS, DS, ES, FS, GS, SS) before
 * calling the ordinary MiniOS UEFI entry.  For v1 descriptors only CR3 is
 * available.
 */
#include "efi.h"

EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable);
void bootapp_restore_firmware_context(const void *processor_state);
void bootapp_restore_application_context(const void *context);

typedef struct __attribute__((packed)) {
    UINT32 Version;
    UINT32 Unknown;
    EFI_HANDLE ImageHandle;
    EFI_SYSTEM_TABLE *SystemTable;
} BL_FIRMWARE_DESCRIPTOR_V1;

typedef struct __attribute__((packed)) {
    UINT64 Cr3;
    UINT16 GdtrLimit;
    UINT64 GdtrBase;
    UINT16 IdtrLimit;
    UINT64 IdtrBase;
    UINT16 Ldtr;
    UINT16 Cs;
    UINT16 Ds;
    UINT16 Es;
    UINT16 Fs;
    UINT16 Gs;
    UINT16 Ss;
    UINT8  TranslationEnabled;
    UINT8  Reserved;
} BL_FIRMWARE_PROCESSOR_STATE_X64;

typedef struct __attribute__((packed)) {
    UINT32 Version;
    UINT32 Unknown;
    EFI_HANDLE ImageHandle;
    EFI_SYSTEM_TABLE *SystemTable;
    UINT32 Reserved18;
    BL_FIRMWARE_PROCESSOR_STATE_X64 State;
} BL_FIRMWARE_DESCRIPTOR_X64;

typedef struct __attribute__((packed)) {
    UINT64 Cr3;
    UINT16 GdtrLimit;
    UINT64 GdtrBase;
    UINT16 IdtrLimit;
    UINT64 IdtrBase;
    UINT16 Ldtr;
    UINT16 Cs;
    UINT16 Ds;
    UINT16 Es;
    UINT16 Fs;
    UINT16 Gs;
    UINT16 Ss;
    UINT64 Rflags;
} BOOTAPP_APP_CONTEXT;

typedef struct __attribute__((packed)) {
    UINT32 Signature[2];
    UINT32 Version;
    UINT32 Size;
    UINT32 ImageType;
    UINT32 MemoryTranslationType;
    UINT64 ImageBase;
    UINT32 ImageSize;
    UINT32 MemoryDataOffset;
    UINT32 AppEntryOffset;
    UINT32 BootDeviceOffset;
    UINT32 FirmwareParametersOffset;
    UINT32 ReturnArgumentsOffset;
} BOOT_APPLICATION_PARAMETER_BLOCK;

_Static_assert(__builtin_offsetof(BOOT_APPLICATION_PARAMETER_BLOCK, FirmwareParametersOffset) == 0x30,
               "FirmwareParametersOffset offset");
_Static_assert(__builtin_offsetof(BL_FIRMWARE_DESCRIPTOR_X64, State) == 0x1c,
               "processor state offset");
_Static_assert(__builtin_offsetof(BL_FIRMWARE_PROCESSOR_STATE_X64, Ss) == 0x28,
               "SS offset");

static BOOTAPP_APP_CONTEXT gAppContext;

static void dbg_putc(unsigned char c)
{
    __asm__ volatile("outb %0, $0xE9" : : "a"(c));
}

static void dbg_str(const char *s)
{
    while (*s) {
        dbg_putc((unsigned char)*s++);
    }
}

static void dbg_hex64(UINT64 v)
{
    int i;

    for (i = 60; i >= 0; i -= 4) {
        unsigned int n = (unsigned int)((v >> i) & 0xFULL);
        dbg_putc((unsigned char)(n < 10 ? ('0' + n) : ('A' + n - 10)));
    }
}

static void save_app_context(BOOTAPP_APP_CONTEXT *c)
{
    struct __attribute__((packed)) {
        UINT16 limit;
        UINT64 base;
    } d;
    UINT16 v;

    __asm__ volatile("mov %%cr3, %0" : "=r"(c->Cr3));
    __asm__ volatile("sgdt %0" : "=m"(d));
    c->GdtrLimit = d.limit;
    c->GdtrBase = d.base;
    __asm__ volatile("sidt %0" : "=m"(d));
    c->IdtrLimit = d.limit;
    c->IdtrBase = d.base;
    __asm__ volatile("sldt %0" : "=m"(v));
    c->Ldtr = v;
    __asm__ volatile("mov %%cs, %0" : "=rm"(v));
    c->Cs = v;
    __asm__ volatile("mov %%ds, %0" : "=rm"(v));
    c->Ds = v;
    __asm__ volatile("mov %%es, %0" : "=rm"(v));
    c->Es = v;
    __asm__ volatile("mov %%fs, %0" : "=rm"(v));
    c->Fs = v;
    __asm__ volatile("mov %%gs, %0" : "=rm"(v));
    c->Gs = v;
    __asm__ volatile("mov %%ss, %0" : "=rm"(v));
    c->Ss = v;
    __asm__ volatile("pushfq; popq %0" : "=r"(c->Rflags));
}

EFI_STATUS bootapp_entry(void *BootAppParameters)
{
    BOOT_APPLICATION_PARAMETER_BLOCK *params = BootAppParameters;
    BL_FIRMWARE_DESCRIPTOR_X64 *fw;
    EFI_HANDLE image_handle;
    EFI_SYSTEM_TABLE *system_table;
    EFI_STATUS status;

    dbg_str("BOOTAPP_ENTRY\n");
    if (params == 0) {
        dbg_str("NULL_PARAMS\n");
        return 1ULL;
    }
    dbg_str("BPVER="); dbg_hex64(params->Version);
    dbg_str(" BPXLT="); dbg_hex64(params->MemoryTranslationType);
    dbg_str(" FWPAOFF="); dbg_hex64(params->FirmwareParametersOffset);
    dbg_str("\n");

    if (params->FirmwareParametersOffset == 0 ||
        params->MemoryTranslationType != 0 /* physical translation */) {
        dbg_str("BAD_PARAMS_OR_VIRTUAL\n");
        return 1ULL;
    }

    fw = (BL_FIRMWARE_DESCRIPTOR_X64 *)((UINT8 *)params +
                                       params->FirmwareParametersOffset);
    dbg_str("FWDESC_VER="); dbg_hex64(fw->Version);
    dbg_str(" IMG="); dbg_hex64((UINT64)(UINTN)fw->ImageHandle);
    dbg_str(" ST="); dbg_hex64((UINT64)(UINTN)fw->SystemTable);
    dbg_str("\n");
    if (fw->Version == 0 || fw->SystemTable == 0) {
        dbg_str("BAD_FWDESC\n");
        return 1ULL;
    }

    image_handle = fw->ImageHandle;
    system_table = fw->SystemTable;

    if (fw->Version >= 2) {
        dbg_str("FWSTATE cr3="); dbg_hex64(fw->State.Cr3);
        dbg_str(" gdt="); dbg_hex64(fw->State.GdtrBase);
        dbg_str(":"); dbg_hex64(fw->State.GdtrLimit);
        dbg_str(" idt="); dbg_hex64(fw->State.IdtrBase);
        dbg_str(":"); dbg_hex64(fw->State.IdtrLimit);
        dbg_str(" cs="); dbg_hex64(fw->State.Cs);
        dbg_str(" ss="); dbg_hex64(fw->State.Ss);
        dbg_str(" ldt="); dbg_hex64(fw->State.Ldtr);
        dbg_str("\n");
    }

    save_app_context(&gAppContext);
    dbg_str("APPSTATE cr3="); dbg_hex64(gAppContext.Cr3);
    dbg_str(" gdt="); dbg_hex64(gAppContext.GdtrBase);
    dbg_str(" idt="); dbg_hex64(gAppContext.IdtrBase);
    dbg_str(" cs="); dbg_hex64(gAppContext.Cs);
    dbg_str("\n");

    dbg_str("SWITCH_FW\n");
    if (fw->Version >= 2) {
        bootapp_restore_firmware_context(&fw->State);
    } else {
        __asm__ volatile("mov %0, %%cr3" : : "r"(fw->State.Cr3) : "memory");
        __asm__ volatile("sti");
    }
    dbg_str("IN_FW_CTX\n");

    status = efi_main(image_handle, system_table);

    dbg_str("EFIMAIN_RETURNED status="); dbg_hex64((UINT64)status); dbg_str("\n");
    bootapp_restore_application_context(&gAppContext);
    dbg_str("BACK_IN_APP_CTX\n");
    return status;
}
