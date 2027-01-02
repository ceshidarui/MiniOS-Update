#include "ahci.h"
#include "pci.h"
#include "string.h"

/*
 * Minimal polled AHCI driver (no interrupts, one port, one sector per
 * command).  Register layout from the AHCI 1.3 specification.
 */

/* Generic host control registers (offsets from ABAR). */
#define AHCI_CAP        0x00u
#define AHCI_GHC        0x04u
#define AHCI_PI         0x0Cu

#define GHC_AE          0x80000000u     /* AHCI enable */
#define GHC_IE          0x00000002u     /* global interrupt enable */

/* Per-port registers: 0x100 + port * 0x80. */
#define P_CLB           0x00u
#define P_CLBU          0x04u
#define P_FB            0x08u
#define P_FBU           0x0Cu
#define P_IS            0x10u
#define P_IE            0x14u
#define P_CMD           0x18u
#define P_TFD           0x20u
#define P_SIG           0x24u
#define P_SSTS          0x28u
#define P_SERR          0x30u
#define P_SACT          0x34u
#define P_CI            0x38u

#define P_CMD_ST        0x00000001u     /* start command processing */
#define P_CMD_FRE       0x00000010u     /* FIS receive enable */
#define P_CMD_CR        0x00008000u     /* command list running */
#define P_CMD_FR        0x00010000u     /* FIS receive running */

#define P_TFD_ERR       0x00000001u
#define P_TFD_DRQ       0x00000008u
#define P_TFD_BSY       0x00000080u

#define P_IS_TFES       0x40000000u     /* task file error */
#define P_IS_HBFS       0x20000000u     /* host bus fatal */
#define P_IS_HBDS       0x10000000u     /* host bus data */
#define P_IS_IFS        0x08000000u     /* interface fatal */
#define P_IS_INFS       0x04000000u     /* interface non-fatal */
#define P_IS_OFS        0x01000000u     /* overflow */
#define P_IS_IPC        0x00800000u     /* incorrect port multiplier */
#define P_IS_ERR_MASK   (P_IS_TFES | P_IS_HBFS | P_IS_HBDS | P_IS_IFS | \
                         P_IS_INFS | P_IS_OFS | P_IS_IPC)

#define ATA_CMD_READ_DMA_EXT   0x25u
#define ATA_CMD_WRITE_DMA_EXT  0x35u
#define ATA_CMD_FLUSH_EXT      0xEAu

#define AHCI_SIG_ATA    0x00000101u

/*
 * One page holding the command list (1 KiB, must be 1 KiB aligned and
 * not cross a 4 KiB boundary), the FIS receive area (256 bytes), one
 * command table with its PRDT, and the single-sector bounce buffer.
 */
static struct {
    uint8_t clb[1024];
    uint8_t fis[256];
    uint8_t ctbl[512];
    uint8_t bounce[512];
} ahci_mem __attribute__((aligned(4096)));

static uint32_t abar_base;
static int ahci_port = -1;
static int ahci_ready;

static inline uint32_t ahci_r(uint32_t off)
{
    return *(volatile uint32_t *)(uint32_t)(abar_base + off);
}

static inline void ahci_w(uint32_t off, uint32_t value)
{
    *(volatile uint32_t *)(uint32_t)(abar_base + off) = value;
}

static uint32_t port_base(int port)
{
    return 0x100u + (uint32_t)port * 0x80u;
}

static int ahci_find_controller(uint8_t *out_dev, uint8_t *out_func)
{
    for (uint8_t dev = 0; dev < 32; dev++) {
        for (uint8_t func = 0; func < 8; func++) {
            uint32_t id = pci_read32(0, dev, func, 0x00);
            uint32_t cls;

            if ((id & 0xFFFFu) == PCI_VENDOR_INVALID) {
                continue;
            }
            cls = pci_read32(0, dev, func, 0x08);
            /* class 0x01 (mass storage), subclass 0x06 (SATA), prog-if 0x01 (AHCI) */
            if ((cls >> 24) == 0x01u &&
                ((cls >> 16) & 0xFFu) == 0x06u &&
                ((cls >> 8) & 0xFFu) == 0x01u) {
                *out_dev = dev;
                *out_func = func;
                return 0;
            }
        }
    }
    return -1;
}

static void ahci_stop_port(int port)
{
    uint32_t b = port_base(port);
    uint32_t cmd;

    cmd = ahci_r(b + P_CMD);
    if (cmd & P_CMD_ST) {
        ahci_w(b + P_CMD, cmd & ~P_CMD_ST);
        for (uint32_t i = 0; i < 2000000u; i++) {
            if (!(ahci_r(b + P_CMD) & P_CMD_CR)) {
                break;
            }
        }
    }
    cmd = ahci_r(b + P_CMD);
    if (cmd & P_CMD_FRE) {
        ahci_w(b + P_CMD, cmd & ~P_CMD_FRE);
        for (uint32_t i = 0; i < 2000000u; i++) {
            if (!(ahci_r(b + P_CMD) & P_CMD_FR)) {
                break;
            }
        }
    }
}

static int ahci_setup_port(int port)
{
    uint32_t b = port_base(port);
    uint32_t ssts = ahci_r(b + P_SSTS);

    if ((ssts & 0x0Fu) != 0x03u) {
        return -1;                  /* DET: no device / no communication */
    }
    if (((ssts >> 8) & 0x0Fu) != 0x01u) {
        return -1;                  /* IPM: interface not active */
    }
    if (ahci_r(b + P_SIG) != AHCI_SIG_ATA) {
        return -1;                  /* not a plain ATA disk (ATAPI etc.) */
    }

    ahci_stop_port(port);

    ahci_w(b + P_IS, 0xFFFFFFFFu);
    ahci_w(b + P_IE, 0u);
    ahci_w(b + P_SERR, 0xFFFFFFFFu);
    ahci_w(b + P_SACT, 0u);

    memset(ahci_mem.clb, 0, sizeof(ahci_mem.clb));
    memset(ahci_mem.fis, 0, sizeof(ahci_mem.fis));
    memset(ahci_mem.ctbl, 0, sizeof(ahci_mem.ctbl));

    ahci_w(b + P_CLB, (uint32_t)(uintptr_t)ahci_mem.clb);
    ahci_w(b + P_CLBU, 0u);
    ahci_w(b + P_FB, (uint32_t)(uintptr_t)ahci_mem.fis);
    ahci_w(b + P_FBU, 0u);

    ahci_w(b + P_CMD, ahci_r(b + P_CMD) | P_CMD_FRE);
    ahci_w(b + P_CMD, ahci_r(b + P_CMD) | P_CMD_ST);
    return 0;
}

static int ahci_wait_idle(uint32_t b)
{
    for (uint32_t i = 0; i < 5000000u; i++) {
        uint32_t tfd = ahci_r(b + P_TFD);
        if (!(tfd & P_TFD_BSY) && !(tfd & P_TFD_DRQ) && !(ahci_r(b + P_CI) & 1u)) {
            return 0;
        }
    }
    return -1;
}

/* Issue one ATA command through command slot 0 and wait for completion. */
static int ahci_exec(int port, uint8_t opcode, uint32_t lba, uint16_t count,
                     int is_write, uint32_t dma_addr, uint32_t bytes)
{
    uint32_t b = port_base(port);
    uint8_t *cfis = ahci_mem.ctbl;
    uint32_t *hdr = (uint32_t *)ahci_mem.clb;
    uint32_t prdtl;

    if (ahci_wait_idle(b) != 0) {
        return -1;
    }

    memset(ahci_mem.ctbl, 0, 128);
    cfis[0] = 0x27u;                /* Register - Host to Device FIS */
    cfis[1] = 0x80u;                /* C=1: update the command register */
    cfis[2] = opcode;
    cfis[4] = (uint8_t)(lba & 0xFFu);
    cfis[5] = (uint8_t)((lba >> 8) & 0xFFu);
    cfis[6] = (uint8_t)((lba >> 16) & 0xFFu);
    cfis[7] = 0x40u;                /* device: LBA mode */
    cfis[8] = (uint8_t)((lba >> 24) & 0xFFu);
    cfis[12] = (uint8_t)(count & 0xFFu);
    cfis[13] = (uint8_t)((count >> 8) & 0xFFu);

    prdtl = (dma_addr != 0u) ? 1u : 0u;
    hdr[0] = 5u | (is_write ? (1u << 6) : 0u) | (prdtl << 16);
    hdr[1] = 0u;
    hdr[2] = (uint32_t)(uintptr_t)ahci_mem.ctbl;
    hdr[3] = 0u;

    if (prdtl != 0u) {
        uint32_t *prd = (uint32_t *)(ahci_mem.ctbl + 0x80);
        prd[0] = dma_addr;
        prd[1] = 0u;
        prd[2] = 0u;
        prd[3] = ((bytes - 1u) & 0x3FFFFFu) | (1u << 31);
    }

    ahci_w(b + P_IS, 0xFFFFFFFFu);
    ahci_w(b + P_CI, 1u);

    for (uint32_t i = 0; i < 5000000u; i++) {
        if (!(ahci_r(b + P_CI) & 1u)) {
            break;
        }
        if (i == 5000000u - 1u) {
            return -1;
        }
    }

    if ((ahci_r(b + P_IS) & P_IS_ERR_MASK) != 0u ||
        (ahci_r(b + P_TFD) & P_TFD_ERR) != 0u) {
        return -1;
    }
    return 0;
}

int ahci_init(uint32_t probe_lba)
{
    uint8_t dev, func;
    uint32_t raw_bar, pi, cap;
    int nports;

    ahci_ready = 0;
    ahci_port = -1;

    if (ahci_find_controller(&dev, &func) != 0) {
        return 0;
    }
    raw_bar = pci_read32(0, dev, func, 0x24);       /* BAR5 = ABAR */
    if (raw_bar == 0u || raw_bar == 0xFFFFFFFFu) {
        return 0;
    }
    abar_base = raw_bar & 0xFFFFFFF0u;
    pci_enable_device(0, dev, func);

    if (!(ahci_r(AHCI_GHC) & GHC_AE)) {
        ahci_w(AHCI_GHC, ahci_r(AHCI_GHC) | GHC_AE);
    }
    ahci_w(AHCI_GHC, ahci_r(AHCI_GHC) & ~GHC_IE);

    cap = ahci_r(AHCI_CAP);
    pi = ahci_r(AHCI_PI);
    nports = (int)(cap & 0x1Fu) + 1;
    if (nports > 32) {
        nports = 32;
    }

    for (int p = 0; p < nports; p++) {
        if (!(pi & (1u << p))) {
            continue;
        }
        if (ahci_setup_port(p) != 0) {
            continue;
        }
        if (ahci_exec(p, ATA_CMD_READ_DMA_EXT, probe_lba, 1u, 0,
                      (uint32_t)(uintptr_t)ahci_mem.bounce, 512u) == 0 &&
            ahci_mem.bounce[510] == 0x55u && ahci_mem.bounce[511] == 0xAAu) {
            ahci_port = p;
            ahci_ready = 1;
            return 1;
        }
        ahci_stop_port(p);
    }
    return 0;
}

int ahci_read_sectors(uint32_t lba, void *buffer, uint8_t count)
{
    uint8_t *dst = (uint8_t *)buffer;

    if (!ahci_ready || ahci_port < 0) {
        return -1;
    }
    for (uint8_t i = 0; i < count; i++) {
        if (ahci_exec(ahci_port, ATA_CMD_READ_DMA_EXT, lba + i, 1u, 0,
                      (uint32_t)(uintptr_t)ahci_mem.bounce, 512u) != 0) {
            return -1;
        }
        memcpy(dst, ahci_mem.bounce, 512u);
        dst += 512;
    }
    return 0;
}

int ahci_write_sectors(uint32_t lba, const void *buffer, uint8_t count)
{
    const uint8_t *src = (const uint8_t *)buffer;

    if (!ahci_ready || ahci_port < 0) {
        return -1;
    }
    for (uint8_t i = 0; i < count; i++) {
        memcpy(ahci_mem.bounce, src, 512u);
        if (ahci_exec(ahci_port, ATA_CMD_WRITE_DMA_EXT, lba + i, 1u, 1,
                      (uint32_t)(uintptr_t)ahci_mem.bounce, 512u) != 0) {
            return -1;
        }
        src += 512;
    }
    (void)ahci_exec(ahci_port, ATA_CMD_FLUSH_EXT, 0u, 0u, 0, 0u, 0u);
    return 0;
}