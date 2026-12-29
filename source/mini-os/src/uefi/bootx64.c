/*
 * MiniOS UEFI boot loader (x86_64 PE32+ EFI application).
 *
 * The firmware runs this 64-bit application from C:\EFI\BOOT\BOOTX64.EFI.
 * It finds the MiniOS disk by its MBR signature, copies the raw 32-bit
 * kernel (LBA 1, length stored in the MBR at 0x1B0) to 0x02000000, hands
 * over the ACPI RSDP address and the "no BIOS" marker, programs the VGA
 * back into 80x25 text mode, and finally leaves long mode and jumps to
 * the existing 32-bit kernel entry point unchanged.
 */
#include "efi.h"
#include "font8x16.h"

#define KERNEL_LOAD_ADDR     0x02000000ULL
#define KERNEL_RESERVE_PAGES 1792ULL      /* 0x02000000 .. 0x02700000 */
#define MBR_SECTOR_FIELD     0x1B0U
#define MBR_SECTOR_MAGIC     0xB07CU
#define PART_BASE_FIELD      0x1B4U
#define PART_MAGIC_FIELD     0x1B8U
#define PART_MAGIC           0x54524150U  /* "PART" */
#define RAW_KERNEL_LBA       1ULL
#define PART_KERNEL_LBA      2095104ULL   /* C: + D: size, tail of partition */
#define ACPI_HANDOFF_ADDR    0x7D00U
#define ACPI_HANDOFF_MAGIC   0x55454649U  /* "UEFI" tag in little-endian */
#define BOOT_DRIVE_ADDR      0x7D80U      /* 0xFF disables BIOS INT 13h */

#define READ_CHUNK_SECTORS   32U

_Static_assert(__builtin_offsetof(EFI_SYSTEM_TABLE, ConOut) == 64, "ConOut offset");
_Static_assert(__builtin_offsetof(EFI_SYSTEM_TABLE, BootServices) == 96, "BootServices offset");
_Static_assert(__builtin_offsetof(EFI_SYSTEM_TABLE, NumberOfTableEntries) == 104, "table count offset");
_Static_assert(__builtin_offsetof(EFI_SYSTEM_TABLE, ConfigurationTable) == 112, "config table offset");
_Static_assert(__builtin_offsetof(EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL, OutputString) == 8, "OutputString offset");
_Static_assert(__builtin_offsetof(EFI_BOOT_SERVICES, AllocatePages) == 40, "AllocatePages offset");
_Static_assert(__builtin_offsetof(EFI_BOOT_SERVICES, GetMemoryMap) == 56, "GetMemoryMap offset");
_Static_assert(__builtin_offsetof(EFI_BOOT_SERVICES, AllocatePool) == 64, "AllocatePool offset");
_Static_assert(__builtin_offsetof(EFI_BOOT_SERVICES, FreePool) == 72, "FreePool offset");
_Static_assert(__builtin_offsetof(EFI_BOOT_SERVICES, HandleProtocol) == 152, "HandleProtocol offset");
_Static_assert(__builtin_offsetof(EFI_BOOT_SERVICES, ExitBootServices) == 232, "ExitBootServices offset");
_Static_assert(__builtin_offsetof(EFI_BOOT_SERVICES, SetWatchdogTimer) == 256, "SetWatchdogTimer offset");
_Static_assert(__builtin_offsetof(EFI_BOOT_SERVICES, LocateHandleBuffer) == 312, "LocateHandleBuffer offset");
_Static_assert(__builtin_offsetof(EFI_BLOCK_IO_PROTOCOL, ReadBlocks) == 24, "ReadBlocks offset");

static const EFI_GUID gBlockIoGuid = {
    0x964e5b21U, 0x6459U, 0x11d2U,
    {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}
};
static const EFI_GUID gAcpi20Guid = {
    0x8868e871U, 0xe4f1U, 0x11d3U,
    {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}
};
static const EFI_GUID gAcpi10Guid = {
    0xeb9d2d30U, 0x2d88U, 0x11d3U,
    {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}
};

static UINT8 gIoBuf[READ_CHUNK_SECTORS * 512U] __attribute__((aligned(4096)));

extern void uefi_drop_to_32(UINT32 rsdp_low, UINT32 part_base)
    __attribute__((noreturn));

static UINT32 get_le32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) |
           ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

static void print_msg(EFI_SYSTEM_TABLE *st, const CHAR16 *msg)
{
    if (st != 0 && st->ConOut != 0) {
        st->ConOut->OutputString(st->ConOut, (CHAR16 *)msg);
    }
}

static int guid_equal(const EFI_GUID *a, const EFI_GUID *b)
{
    UINT32 i;

    if (a->Data1 != b->Data1 || a->Data2 != b->Data2 ||
        a->Data3 != b->Data3) {
        return 0;
    }
    for (i = 0; i < 8; i++) {
        if (a->Data4[i] != b->Data4[i]) {
            return 0;
        }
    }
    return 1;
}

static int mem_eq(const UINT8 *a, const char *b, UINT32 n)
{
    UINT32 i;

    for (i = 0; i < n; i++) {
        if (a[i] != (UINT8)b[i]) {
            return 0;
        }
    }
    return 1;
}

static UINT32 find_rsdp_low(EFI_SYSTEM_TABLE *st)
{
    UINTN i;
    UINT32 pass;
    const EFI_GUID *want[2];

    if (st == 0 || st->ConfigurationTable == 0 || st->NumberOfTableEntries == 0) {
        return 0;
    }
    want[0] = &gAcpi20Guid;
    want[1] = &gAcpi10Guid;
    for (pass = 0; pass < 2; pass++) {
        for (i = 0; i < st->NumberOfTableEntries; i++) {
            UINT64 addr;
            UINT8 *p;

            if (!guid_equal(&st->ConfigurationTable[i].Guid, want[pass])) {
                continue;
            }
            addr = (UINT64)(UINTN)st->ConfigurationTable[i].VendorTable;
            if (addr == 0 || addr > 0xFFFFFFFFULL) {
                continue;
            }
            p = (UINT8 *)(UINTN)addr;
            if (mem_eq(p, "RSD PTR ", 8)) {
                return (UINT32)addr;
            }
        }
    }
    return 0;
}

static void copy_bytes(UINT8 *dst, const UINT8 *src, UINT32 len)
{
    UINT32 i;

    for (i = 0; i < len; i++) {
        dst[i] = src[i];
    }
}

/* Returns 1 when a MiniOS disk/partition was found and the kernel was read.
 * Supports two layouts:
 *   - standalone raw disk: MBR at LBA 0, kernel at LBA 1, no "PART" magic.
 *   - partition install: FAT16 boot sector at partition LBA 0 carries
 *     0xB07C magic, kernel sector count, absolute partition base at 0x1B4
 *     and "PART" magic at 0x1B8; raw kernel is at partition LBA 2095104.
 */
static int load_kernel(EFI_BOOT_SERVICES *bs, UINT32 *part_base_out)
{
    EFI_HANDLE *handles = 0;
    UINTN handle_count = 0;
    EFI_STATUS status;
    UINTN i;
    EFI_PHYSICAL_ADDRESS load_addr = KERNEL_LOAD_ADDR;
    int loaded = 0;

    *part_base_out = 0;

    status = bs->LocateHandleBuffer(EFI_LOCATE_SEARCH_TYPE_BY_PROTOCOL,
                                    (EFI_GUID *)&gBlockIoGuid, 0,
                                    &handle_count, &handles);
    if (status != EFI_SUCCESS || handles == 0) {
        return 0;
    }

    for (i = 0; i < handle_count && !loaded; i++) {
        EFI_BLOCK_IO_PROTOCOL *bio = 0;
        EFI_BLOCK_IO_MEDIA *media;
        UINT32 sectors;
        UINT32 base;
        UINT64 kernel_lba;
        UINT32 read_sectors;
        UINT32 done;

        status = bs->HandleProtocol(handles[i], (EFI_GUID *)&gBlockIoGuid,
                                    (void **)&bio);
        if (status != EFI_SUCCESS || bio == 0 || bio->Media == 0) {
            continue;
        }
        media = bio->Media;
        if (!media->MediaPresent || media->BlockSize != 512U) {
            continue;
        }
        status = bio->ReadBlocks(bio, media->MediaId, 0, 512U, gIoBuf);
        if (status != EFI_SUCCESS) {
            continue;
        }
        if (gIoBuf[510] != 0x55 || gIoBuf[511] != 0xAA) {
            continue;
        }
        if (gIoBuf[MBR_SECTOR_FIELD + 2] != (UINT8)(MBR_SECTOR_MAGIC & 0xFF) ||
            gIoBuf[MBR_SECTOR_FIELD + 3] != (UINT8)(MBR_SECTOR_MAGIC >> 8)) {
            continue;
        }
        sectors = (UINT32)gIoBuf[MBR_SECTOR_FIELD] |
                  ((UINT32)gIoBuf[MBR_SECTOR_FIELD + 1] << 8);
        if (sectors == 0 || (UINT64)sectors * 512ULL > KERNEL_RESERVE_PAGES * 4096ULL) {
            continue;
        }
        if (get_le32(gIoBuf + PART_MAGIC_FIELD) == PART_MAGIC) {
            base = get_le32(gIoBuf + PART_BASE_FIELD);
            if (base == 0) {
                continue;
            }
            kernel_lba = PART_KERNEL_LBA;
        } else {
            base = 0;
            kernel_lba = RAW_KERNEL_LBA;
            if (media->LogicalPartition) {
                continue;
            }
        }
        if (kernel_lba + (UINT64)sectors > media->LastBlock + 1ULL) {
            continue;
        }

        status = bs->AllocatePages(2U /* AllocateAddress */, 2U /* EfiLoaderData */,
                              KERNEL_RESERVE_PAGES, &load_addr);
        if (status != EFI_SUCCESS || load_addr != KERNEL_LOAD_ADDR) {
            return 0;
        }

        done = 0;
        while (done < sectors) {
            read_sectors = sectors - done;
            if (read_sectors > READ_CHUNK_SECTORS) {
                read_sectors = READ_CHUNK_SECTORS;
            }
            status = bio->ReadBlocks(bio, media->MediaId, kernel_lba + done,
                                     read_sectors * 512U, gIoBuf);
            if (status != EFI_SUCCESS) {
                break;
            }
            copy_bytes((UINT8 *)(UINTN)(KERNEL_LOAD_ADDR + (UINT64)done * 512ULL),
                       gIoBuf, read_sectors * 512U);
            done += read_sectors;
        }
        if (done == sectors) {
            loaded = 1;
            *part_base_out = base;
        } else {
        }
    }

    bs->FreePool(handles);
    return loaded;
}

static EFI_STATUS exit_boot_services(EFI_HANDLE image, EFI_BOOT_SERVICES *bs)
{
    void *map = 0;
    UINTN cap = 64U * 1024U;
    UINT32 attempt;

    if (bs->AllocatePool(2U, cap, &map) != EFI_SUCCESS || map == 0) {
        return 1;
    }
    for (attempt = 0; attempt < 8U; attempt++) {
        UINTN size = cap;
        UINTN key = 0;
        UINTN desc_size = 0;
        UINT32 desc_ver = 0;
        EFI_STATUS status;

        status = bs->GetMemoryMap(&size, (EFI_MEMORY_DESCRIPTOR *)map,
                                  &key, &desc_size, &desc_ver);
        if (status == EFI_BUFFER_TOO_SMALL) {
            void *bigger = 0;
            UINTN new_cap = size + 4096U;

            if (bs->AllocatePool(2U, new_cap, &bigger) != EFI_SUCCESS) {
                return 1;
            }
            bs->FreePool(map);
            map = bigger;
            cap = new_cap;
            continue;
        }
        if (status != EFI_SUCCESS) {
            return status;
        }
        status = bs->ExitBootServices(image, key);
        if (status == EFI_SUCCESS) {
            return EFI_SUCCESS;
        }
    }
    return 1;
}

static inline UINT8 inb(UINT16 port)
{
    UINT8 v;

    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static inline void outb(UINT16 port, UINT8 v)
{
    __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}

static inline void outw(UINT16 port, UINT16 v)
{
    __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(port));
}

static int is_hyperv(void)
{
    UINT32 a = 1, b, c, d;

    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if ((c & (1U << 31)) == 0) {
        return 0;
    }
    a = 0x40000000U;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    return b == 0x7263694DU && c == 0x666F736FU && d == 0x76482074U;
}

static void dispi_write(UINT16 index, UINT16 value)
{
    outw(0x1CE, index);
    outw(0x1CF, value);
}

/* Put the standard VGA back into 80x25 text mode after ExitBootServices;
   the same register set the kernel's gfx_restore_text() uses. */
static void vga_text_mode(void)
{
    static const UINT8 seq[5] = {0x03, 0x01, 0x03, 0x00, 0x02};
    static const UINT8 crtc[25] = {
        0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F,
        0x00, 0x4F, 0x0D, 0x0E, 0x00, 0x00, 0x00, 0x00,
        0x9C, 0x8E, 0x8F, 0x28, 0x1F, 0x96, 0xB9, 0xA3,
        0xFF
    };
    static const UINT8 gdc[9] = {0x00, 0x00, 0x00, 0x00, 0x00,
                                 0x10, 0x0E, 0x00, 0xFF};
    static const UINT8 atc[21] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x14, 0x07,
        0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F,
        0x0C, 0x00, 0x0F, 0x08, 0x00
    };
    int i;

    dispi_write(0x04, 0x0000);       /* disable Bochs/QEMU VBE extension */
    {
        /* Bit 0 (IOAS) must be 1: with it clear the VGA is in monochrome
           mode, the CRTC lives at 0x3B4/0x3B5 and every 0x3D4/0x3D5 write
           below is ignored (QEMU/OVMF leave the misc register at 0).
           Bit 1 enables the video RAM.  Keep the clock bits (3..2) as the
           firmware set them on Hyper-V, where the 25 MHz switch is fatal;
           elsewhere force 25 MHz to match the 8-dot cells. */
        UINT8 misc = (UINT8)(inb(0x3CC) | 0x03);
        if (!is_hyperv()) {
            misc &= (UINT8)~0x0CU;
        }
        outb(0x3C2, misc);
    }
    for (i = 0; i < 5; i++) {
        outb(0x3C4, (UINT8)i);
        outb(0x3C5, seq[i]);
    }
    outb(0x3D4, 0x11);
    outb(0x3D5, 0x0E);
    for (i = 0; i < 25; i++) {
        outb(0x3D4, (UINT8)i);
        outb(0x3D5, crtc[i]);
    }
    for (i = 0; i < 9; i++) {
        outb(0x3CE, (UINT8)i);
        outb(0x3CF, gdc[i]);
    }
    (void)inb(0x3DA);
    for (i = 0; i < 21; i++) {
        outb(0x3C0, (UINT8)i);
        outb(0x3C0, atc[i]);
    }
    outb(0x3C0, 0x20);
}

/* Standard VGA text-mode 16-colour DAC palette (6-bit RGB). */
static void vga_upload_palette(void)
{
    static const UINT8 pal[16][3] = {
        {0x00, 0x00, 0x00}, {0x00, 0x00, 0x2A}, {0x00, 0x2A, 0x00},
        {0x00, 0x2A, 0x2A}, {0x2A, 0x00, 0x00}, {0x2A, 0x00, 0x2A},
        {0x2A, 0x15, 0x00}, {0x2A, 0x2A, 0x2A}, {0x15, 0x15, 0x15},
        {0x15, 0x15, 0x3F}, {0x15, 0x3F, 0x15}, {0x15, 0x3F, 0x3F},
        {0x3F, 0x15, 0x15}, {0x3F, 0x15, 0x3F}, {0x3F, 0x3F, 0x15},
        {0x3F, 0x3F, 0x3F}
    };
    UINT32 i;

    outb(0x3C6, 0xFF);
    outb(0x3C8, 0x00);
    for (i = 0; i < 16U; i++) {
        outb(0x3C9, pal[i][0]);
        outb(0x3C9, pal[i][1]);
        outb(0x3C9, pal[i][2]);
    }
}

/* Restore the VGA character-generator plane with a standard 8x16 font.
   UEFI firmware leaves the legacy text-mode font plane empty, so without
   this every character cell renders as a solid block. */
static void vga_upload_font(void)
{
    volatile UINT8 *window = (volatile UINT8 *)0xA0000;
    UINT32 code;
    UINT32 row;

    outb(0x3CE, 0x05);
    outb(0x3CF, 0x00);
    outb(0x3CE, 0x06);
    outb(0x3CF, 0x04);
    outb(0x3C4, 0x02);
    outb(0x3C5, 0x04);
    outb(0x3C4, 0x04);
    outb(0x3C5, 0x06);
    outb(0x3CE, 0x04);
    outb(0x3CF, 0x02);

    for (code = 0; code < 256U; code++) {
        for (row = 0; row < 16U; row++) {
            window[code * 32U + row] = gFont8x16[code][row];
        }
        for (row = 16U; row < 32U; row++) {
            window[code * 32U + row] = 0;
        }
    }

    outb(0x3C4, 0x02);
    outb(0x3C5, 0x03);
    outb(0x3C4, 0x04);
    outb(0x3C5, 0x02);
    outb(0x3CE, 0x04);
    outb(0x3CF, 0x00);
    outb(0x3CE, 0x05);
    outb(0x3CF, 0x10);
    outb(0x3CE, 0x06);
    outb(0x3CF, 0x0E);
}

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    EFI_BOOT_SERVICES *bs;
    UINT32 rsdp;
    UINT32 part_base;

    if (st == 0 || st->BootServices == 0) {
        return 1;
    }
    bs = (EFI_BOOT_SERVICES *)st->BootServices;

    bs->SetWatchdogTimer(0, 0, 0, 0);
    if (!load_kernel(bs, &part_base)) {
        print_msg(st, (const CHAR16 *)L"MiniOS UEFI: kernel not found or load failed.\r\n");
        return 1;
    }

    rsdp = find_rsdp_low(st);
    if (exit_boot_services(image, bs) != EFI_SUCCESS) {
        /* Boot services are still alive on failure. */
        print_msg(st, (const CHAR16 *)L"MiniOS UEFI: ExitBootServices failed.\r\n");
        return 1;
    }

    __asm__ volatile("cli");
    vga_text_mode();
    vga_upload_palette();
    vga_upload_font();
    uefi_drop_to_32(rsdp, part_base);
}
