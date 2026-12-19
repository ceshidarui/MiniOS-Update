#include "acpi.h"
#include "string.h"

/*
 * ACPI table walker, just enough to power the machine off the way the
 * firmware expects.
 *
 * Why this exists: the old `exit` wrote 0x2000/0x3400 to I/O port 0x604, which
 * is where QEMU happens to put PM1a_CNT.  Real firmware (and Hyper-V) put that
 * register somewhere else entirely, so the write went into a hole and the
 * machine just sat there.  The correct move is to read the tables: the RSDT
 * (or XSDT) leads to the FADT, the FADT says where PM1a_CNT lives, and the
 * DSDT says which SLP_TYP value means S5.
 */

#define RSDP_EBDA_PTR ((volatile uint16_t *)0x040E)

/* The UEFI loader stores the ACPI RSDP address here before jumping into the
   32-bit kernel (0x7D00 magic, 0x7D04 low 32 bits of the RSDP pointer). */
#define UEFI_HANDOFF_MAGIC_PTR ((volatile uint32_t *)0x7D00)
#define UEFI_HANDOFF_RSDP_PTR  ((volatile uint32_t *)0x7D04)
#define UEFI_HANDOFF_MAGIC     0x55454649u

static uint8_t *g_root;        /* RSDT or XSDT, 0 until resolved */
static int g_root_is_xsdt;
static uint32_t g_root_entries;

static int sum_is_zero(const uint8_t *p, uint32_t len)
{
    uint8_t sum = 0;
    uint32_t i;

    for (i = 0; i < len; i++) {
        sum = (uint8_t)(sum + p[i]);
    }
    return sum == 0;
}

static uint8_t *scan_rsdp(uint32_t from, uint32_t to, uint32_t step)
{
    uint32_t addr;

    for (addr = from; addr + 20 <= to; addr += step) {
        uint8_t *p = (uint8_t *)(uintptr_t)addr;

        if (memcmp(p, "RSD PTR ", 8) != 0) {
            continue;
        }
        if (!sum_is_zero(p, 20)) {
            continue;
        }
        return p;
    }
    return 0;
}

static int resolve_root(void)
{
    uint8_t *rsdp = 0;
    uint8_t *p;
    uint32_t len = 0;

    if (g_root != 0) {
        return 0;
    }

    if (*UEFI_HANDOFF_MAGIC_PTR == UEFI_HANDOFF_MAGIC) {
        uint32_t addr = *UEFI_HANDOFF_RSDP_PTR;

        if (addr >= 0x1000u) {
            uint8_t *candidate = (uint8_t *)(uintptr_t)addr;

            if (memcmp(candidate, "RSD PTR ", 8) == 0 &&
                sum_is_zero(candidate, 20)) {
                rsdp = candidate;
            }
        }
    }
    if (rsdp == 0) {
        uint32_t ebda = (uint32_t)(*RSDP_EBDA_PTR) << 4;

        if (ebda >= 0x400 && ebda < 0xA0000) {
            rsdp = scan_rsdp(ebda, ebda + 1024, 16);
        }
    }
    if (rsdp == 0) {
        rsdp = scan_rsdp(0xE0000, 0x100000, 16);
    }
    if (rsdp == 0) {
        return -1;
    }

    /* ACPI 2.0+ carries a 64-bit XSDT pointer; only the low 32 bits matter
       here, since everything below 4 GiB is directly addressable. */
    if (rsdp[15] >= 2) {
        uint64_t xsdt = 0;

        memcpy(&xsdt, rsdp + 24, 8);
        if ((uint32_t)xsdt != 0) {
            g_root = (uint8_t *)(uint32_t)xsdt;
            g_root_is_xsdt = 1;
        }
    }
    if (g_root == 0) {
        uint32_t rsdt = 0;

        memcpy(&rsdt, rsdp + 16, 4);
        if (rsdt == 0) {
            return -1;
        }
        g_root = (uint8_t *)rsdt;
        g_root_is_xsdt = 0;
    }

    p = g_root;
    memcpy(&len, p + 4, 4);
    /* header is 36 bytes: signature, length, revision, checksum, OEM ids,
       OEM revision, creator id, creator revision */
    if (len < 36 || len > 0x100000) {
        g_root = 0;
        return -1;
    }
    g_root_entries = (len - 36) / (g_root_is_xsdt ? 8u : 4u);
    return 0;
}

uint8_t *acpi_find_table(const char *sig, uint32_t *len_out)
{
    uint32_t i;

    if (resolve_root() != 0) {
        return 0;
    }

    for (i = 0; i < g_root_entries; i++) {
        uint32_t addr = 0;
        uint8_t *t;

        if (g_root_is_xsdt) {
            uint64_t a64 = 0;

            memcpy(&a64, g_root + 36 + i * 8, 8);
            addr = (uint32_t)a64;
        } else {
            memcpy(&addr, g_root + 36 + i * 4, 4);
        }
        if (addr == 0) {
            continue;
        }
        t = (uint8_t *)addr;
        if (memcmp(t, sig, 4) != 0) {
            continue;
        }
        if (len_out != 0) {
            uint32_t len = 0;

            memcpy(&len, t + 4, 4);
            *len_out = len;
        }
        return t;
    }
    return 0;
}

/* First integer of the AML Name(_S5, Package{...}) object. */
static int aml_s5_typ(const uint8_t *dsdt, uint32_t len)
{
    uint32_t i;

    for (i = 0; i + 5 < len; i++) {
        uint32_t p;
        uint8_t lead;
        uint32_t extra;
        uint8_t numelem;
        uint8_t t;

        if (dsdt[i] != 0x08) {              /* NameOp */
            continue;
        }
        if (memcmp(dsdt + i + 1, "_S5_", 4) != 0) {
            continue;
        }
        p = i + 5;
        if (p >= len || dsdt[p] != 0x12) {  /* PackageOp */
            continue;
        }
        p++;

        lead = dsdt[p];                     /* PkgLength */
        extra = (uint32_t)(lead >> 6);
        if (p + 1u + extra >= len) {
            continue;
        }
        p += 1 + extra;
        if (p >= len) {
            continue;
        }

        numelem = dsdt[p++];
        if (numelem < 1 || p >= len) {
            continue;
        }

        t = dsdt[p];
        if (t == 0x0A && p + 1 < len) {              /* BytePrefix */
            return dsdt[p + 1];
        }
        if (t == 0x0B && p + 2 < len) {              /* WordPrefix */
            return dsdt[p + 1] | (dsdt[p + 2] << 8);
        }
        if (t == 0x0C && p + 4 < len) {              /* DWordPrefix */
            return dsdt[p + 1] | (dsdt[p + 2] << 8) |
                   (dsdt[p + 3] << 16) | (dsdt[p + 4] << 24);
        }
        if (t <= 0x0F) {                             /* Zero..Ones */
            return t;
        }
    }
    return -1;
}

int acpi_power(AcpiPower *out)
{
    uint8_t *fadt;
    uint32_t flen = 0;
    uint32_t pm1a = 0;
    uint32_t pm1b = 0;
    uint32_t dsdt_addr = 0;

    memset(out, 0, sizeof(*out));

    fadt = acpi_find_table("FACP", &flen);
    if (fadt == 0 || flen < 0x48) {
        return -1;
    }

    memcpy(&pm1a, fadt + 0x40, 4);   /* PM1a_CNT_BLK */
    memcpy(&pm1b, fadt + 0x44, 4);   /* PM1b_CNT_BLK */
    if (pm1a == 0) {
        return -1;
    }
    out->pm1a_cnt = (uint16_t)pm1a;
    out->pm1b_cnt = (uint16_t)pm1b;

    memcpy(&dsdt_addr, fadt + 0x28, 4);   /* DSDT */
    if (dsdt_addr != 0) {
        uint8_t *dsdt = (uint8_t *)dsdt_addr;
        uint32_t dlen = 0;

        memcpy(&dlen, dsdt + 4, 4);
        if (dlen > 36 && dlen < 0x100000) {
            int typ = aml_s5_typ(dsdt, dlen);

            if (typ >= 0 && typ <= 7) {
                out->s5_typ = (uint8_t)typ;
                out->have_s5 = 1;
            }
        }
    }
    return 0;
}
