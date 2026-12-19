#include "nic.h"
#include "pci.h"
#include "ports.h"
#include "string.h"
#include "vga.h"
#include "serial.h"
#include "tulip.h"

/*
 * Realtek RTL8139 (PCI 10EC:8139) polled driver.
 *
 * The register block is reached through PCI I/O ports: BAR0 is an I/O-space
 * BAR on both QEMU and the Hyper-V Gen1 legacy adapter.  The BAR value must
 * NOT be dereferenced as a memory pointer; use inb/outb/inw/outw/inl/outl.
 *
 * Behaviour checked against QEMU hw/net/rtl8139.c v6.2.0:
 *  - Reset leaves TxStatus[i] = TxHostOwns (0x2000, host owns = idle).
 *  - Writing TSDd with bit13 clear hands descriptor d to the NIC.  QEMU's
 *    rtl8139_transmit() services only s->currTxDesc and advances it mod 4
 *    after a successful send, so the driver cycles all four descriptors in
 *    lockstep (TSDd = 0x10 + 4d, TSADd = 0x20 + 4d).
 *  - Rx ring is 8192 bytes.  Each packet is a 4-byte header (status u16,
 *    length u16 = frame_len + 4) followed by the frame and a 4-byte CRC;
 *    the hardware write pointer is aligned up to 4 bytes.
 *    CAPR (0x38) write sets internal RxBufPtr = (CAPR + 16) mod 8192.
 *    CBR (0x3A) read returns RxBufAddr with no -16 offset.
 */

#define RTL_VENDOR_ID 0x10ECu
#define RTL_DEVICE_ID 0x8139u

#define R_IDR0     0x00 /* MAC address, 6 bytes */
#define R_TSD0     0x10 /* transmit status descriptor 0 */
#define R_TSAD0    0x20 /* transmit start address descriptor 0 */
#define R_RBSTART  0x30 /* receive buffer start physical address */
#define R_CR       0x37 /* command register */
#define R_CAPR     0x38 /* current address of packet read (16-bit) */
#define R_CBR      0x3A /* current buffer address / write pointer (16-bit) */
#define R_IMR      0x3C /* interrupt mask */
#define R_ISR      0x3E /* interrupt status */
#define R_TCR      0x40 /* transmit configuration */
#define R_RCR      0x44 /* receive configuration */
#define R_CFG1     0x52 /* configuration 1 */

#define CR_RST 0x10u
#define CR_TE  0x04u
#define CR_RE  0x08u

#define TSD_HOST_OWNS 0x2000u
#define TSD_TX_OK     0x8000u

#define RCR_AAP 0x01u /* accept all physical (promiscuous) */
#define RCR_APM 0x02u /* accept physical match */
#define RCR_AM  0x04u /* accept multicast */
#define RCR_AB  0x08u /* accept broadcast */

#define RX_RING_SIZE 8192u
#define RX_BUF_SIZE  (RX_RING_SIZE + 16u)
#define TX_BUF_SIZE  1536u
#define TX_DESC_MASK 3u /* four transmit descriptors */

enum { NIC_NONE = 0, NIC_RTL8139 = 1, NIC_TULIP = 2 };

static uint16_t nic_base;
static uint8_t nic_mac[6];
static int nic_ready;
static int nic_kind = NIC_NONE;
static const char *nic_name_str = "none";

static uint8_t rx_buffer[RX_BUF_SIZE];
static uint8_t tx_buffer[TX_BUF_SIZE];
static uint16_t rx_offset;
static uint8_t tx_desc;

static inline uint8_t nic_r8(uint32_t off)
{
    return inb((uint16_t)(nic_base + off));
}

static inline uint16_t nic_r16(uint32_t off)
{
    return inw((uint16_t)(nic_base + off));
}

static inline uint32_t nic_r32(uint32_t off)
{
    return inl((uint16_t)(nic_base + off));
}

static inline void nic_w8(uint32_t off, uint8_t value)
{
    outb((uint16_t)(nic_base + off), value);
}

static inline void nic_w16(uint32_t off, uint16_t value)
{
    outw((uint16_t)(nic_base + off), value);
}

static inline void nic_w32(uint32_t off, uint32_t value)
{
    outl((uint16_t)(nic_base + off), value);
}

static void dbg_hex8(uint8_t value)
{
    static const char digits[] = "0123456789ABCDEF";
    char text[3];
    text[0] = digits[(value >> 4) & 0xF];
    text[1] = digits[value & 0xF];
    text[2] = '\0';
    serial_write(text);
}

static void dbg_hex32(uint32_t value)
{
    static const char digits[] = "0123456789ABCDEF";
    char text[11];
    int i;
    text[0] = '0';
    text[1] = 'x';
    for (i = 0; i < 8; i++) {
        text[2 + i] = digits[(value >> (28 - 4 * i)) & 0xF];
    }
    text[10] = '\0';
    serial_write(text);
}

static int rtl8139_init(uint8_t bus, uint8_t dev, uint8_t func)
{
    uint32_t bar_raw = pci_read32(bus, dev, func, 0x10);
    uint32_t bar = pci_read_bar(bus, dev, func, 0);

    if (bar == 0) {
        return -1;
    }

    pci_enable_device(bus, dev, func);

    /* This driver drives the RTL8139 through its I/O-space BAR0. */
    if ((bar_raw & 0x1u) == 0u) {
        serial_write("[nic] BAR0 is memory-space; I/O driver cannot use it\n");
        return -1;
    }
    nic_base = (uint16_t)bar;

    /* Power the chip up (LWAKE/LWPTN active high). */
    nic_w8(R_CFG1, 0x00);

    /* Software reset; the RST bit clears when done. */
    nic_w8(R_CR, CR_RST);
    for (int i = 0; i < 200000; i++) {
        if ((nic_r8(R_CR) & CR_RST) == 0) {
            break;
        }
    }

    /* Polled mode: mask all interrupts and clear pending status. */
    nic_w16(R_IMR, 0x0000);
    nic_w16(R_ISR, 0xFFFF);

    /* Receive ring base and initial read pointer (CAPR = offset - 16). */
    nic_w32(R_RBSTART, (uint32_t)rx_buffer);
    rx_offset = 0;
    tx_desc = 0;
    nic_w16(R_CAPR, (uint16_t)(rx_offset - 16));

    /* Accept every packet (promiscuous + physical + multicast + broadcast). */
    nic_w32(R_RCR, RCR_AAP | RCR_APM | RCR_AM | RCR_AB);
    nic_w32(R_TCR, 0x00000000);

    /* Enable receiver and transmitter. */
    nic_w8(R_CR, CR_TE | CR_RE);

    for (int i = 0; i < 6; i++) {
        nic_mac[i] = nic_r8(R_IDR0 + i);
    }

    serial_write("[nic] RTL8139 I/O base ");
    dbg_hex32(bar);
    serial_write(" rawBAR ");
    dbg_hex32(bar_raw);
    serial_write(" MAC ");
    for (int i = 0; i < 6; i++) {
        if (i) serial_putc(':');
        dbg_hex8(nic_mac[i]);
    }
    serial_write("\n");

    nic_ready = 1;
    nic_name_str = "RTL8139";
    return 0;
}

static void nic_show_mac(void);
void nic_debug_stats(void);

int nic_init(void)
{
    uint8_t bus = 0;
    uint8_t dev = 0;
    uint8_t func = 0;

    if (pci_find_device(RTL_VENDOR_ID, RTL_DEVICE_ID,
                        &bus, &dev, &func) == 0) {
        if (rtl8139_init(bus, dev, func) == 0) {
            nic_kind = NIC_RTL8139;
            vga_writeln("NIC: RTL8139 Ethernet ready (polled).");
            return 0;
        }
    }

    /*
     * DEC 21140/tulip: this is what Hyper-V emulates for a Gen1 VM with a
     * "Legacy Network Adapter".  The synthetic adapter needs VMBus, which a
     * bare-metal kernel does not have, so this is the only Hyper-V NIC that
     * can work here.
     */
    if (pci_find_device(TL_VENDOR_ID, TL_DEV_21140,
                        &bus, &dev, &func) == 0 ||
        pci_find_device(TL_VENDOR_ID, TL_DEV_21142,
                        &bus, &dev, &func) == 0) {
        if (tulip_init(bus, dev, func) == 0) {
            char line[80];

            nic_kind = NIC_TULIP;
            nic_ready = 1;
            nic_name_str = "DEC 21140 (tulip)";
            tulip_get_mac(nic_mac);
            nic_show_mac();
            (void)line;
            return 0;
        }
    }

    nic_ready = 0;
    nic_name_str = "none";
    vga_writeln("NIC: no supported Ethernet card found.");
    serial_write("[nic] no supported Ethernet card found\n");
    return -1;
}

static void nic_put_u32(uint32_t v)
{
    char buf[11];
    int n = 0;

    if (v == 0) {
        vga_putc('0');
        return;
    }
    while (v > 0 && n < 10) {
        buf[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0) {
        vga_putc(buf[--n]);
    }
}

static void nic_put_hex32(uint32_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    int b;

    vga_write("0x");
    for (b = 28; b >= 0; b -= 4) {
        vga_putc(hex[(v >> b) & 0xF]);
    }
}

/* Prints the MAC on screen: if Hyper-V hands us a MAC we did not read, every
   frame we send gets dropped by the virtual switch and DHCP dies silently. */
static void nic_show_mac(void)
{
    static const char hex[] = "0123456789ABCDEF";
    int i;

    vga_write("NIC: DEC 21140 (Hyper-V legacy adapter) ready, MAC ");
    for (i = 0; i < 6; i++) {
        if (i) vga_putc(':');
        vga_putc(hex[(nic_mac[i] >> 4) & 0xF]);
        vga_putc(hex[nic_mac[i] & 0xF]);
    }
    vga_writeln(" (polled).");
}

void nic_debug_stats(void)
{
    uint32_t rx = 0, tx = 0, tmo = 0, csr5 = 0;

    if (nic_kind != NIC_TULIP) {
        return;
    }
    tulip_stats(&rx, &tx, &tmo, &csr5);
    vga_write("nic: rx frames ");
    nic_put_u32(rx);
    vga_write(", tx frames ");
    nic_put_u32(tx);
    vga_write(", tx timeouts ");
    nic_put_u32(tmo);
    vga_write(", csr5 ");
    nic_put_hex32(csr5);
    vga_writeln("");
}

int nic_present(void)
{
    return nic_ready;
}

const char *nic_name(void)
{
    return nic_name_str;
}

void nic_get_mac(uint8_t mac[6])
{
    memcpy(mac, nic_mac, 6);
}

int nic_send(const uint8_t *frame, uint32_t len)
{
    uint8_t desc;
    uint16_t tsd;
    uint16_t tsad;
    uint32_t status;
    int timeout;

    if (!nic_ready || frame == 0 || len == 0 || len > TX_BUF_SIZE) {
        return -1;
    }
    if (nic_kind == NIC_TULIP) {
        return tulip_send(frame, len);
    }

    /* Cycle descriptors in lockstep with QEMU's currTxDesc. */
    desc = (uint8_t)(tx_desc & TX_DESC_MASK);
    tsd = (uint16_t)(R_TSD0 + 4u * desc);
    tsad = (uint16_t)(R_TSAD0 + 4u * desc);

    /* Wait for this descriptor to be host-owned (idle). */
    timeout = 300000;
    do {
        status = nic_r32(tsd);
        if (status & TSD_HOST_OWNS) {
            break;
        }
    } while (--timeout > 0);
    if ((status & TSD_HOST_OWNS) == 0) {
        serial_write("[nic] tx: descriptor busy timeout\n");
        return -1;
    }

    memcpy(tx_buffer, frame, len);

    nic_w32(tsad, (uint32_t)tx_buffer);
    /* Length with bit13 clear hands the descriptor to the NIC. */
    nic_w32(tsd, len & 0x1FFFu);

    /* Wait for transmit-OK. */
    timeout = 300000;
    do {
        status = nic_r32(tsd);
        if (status & TSD_TX_OK) {
            break;
        }
    } while (--timeout > 0);
    if ((status & TSD_TX_OK) == 0) {
        serial_write("[nic] tx: TOK timeout\n");
        return -1;
    }

    tx_desc = (uint8_t)((tx_desc + 1u) & TX_DESC_MASK);
    return 0;
}

static void rx_ring_read(uint16_t offset, uint8_t *out, uint32_t len)
{
    uint32_t first = RX_RING_SIZE - (uint32_t)offset;

    if (first >= len) {
        memcpy(out, rx_buffer + offset, len);
        return;
    }

    memcpy(out, rx_buffer + offset, first);
    memcpy(out + first, rx_buffer, len - first);
}

int nic_poll(uint8_t *out, uint32_t maxlen)
{
    uint16_t write_ptr;
    uint8_t header[4];
    uint16_t pkt_status;
    uint16_t header_len;
    uint32_t frame_len;
    uint32_t next;

    if (!nic_ready) {
        return 0;
    }
    if (nic_kind == NIC_TULIP) {
        return tulip_poll(out, maxlen);
    }

    write_ptr = nic_r16(R_CBR);
    if (rx_offset == write_ptr) {
        return 0; /* ring empty */
    }

    rx_ring_read(rx_offset, header, 4);
    pkt_status = (uint16_t)header[0] | ((uint16_t)header[1] << 8);
    header_len = (uint16_t)header[2] | ((uint16_t)header[3] << 8);

    if ((pkt_status & 0x0001u) == 0 || header_len < 4u) {
        /* Invalid/stale header: resync to the hardware write pointer. */
        rx_offset = write_ptr;
        nic_w16(R_CAPR, (uint16_t)(rx_offset - 16));
        return 0;
    }

    /* header_len = frame length + 4 (the trailing CRC). */
    frame_len = (uint32_t)header_len - 4u;
    if (frame_len > maxlen) {
        frame_len = maxlen;
    }

    rx_ring_read((uint16_t)((rx_offset + 4u) % RX_RING_SIZE),
                 out, frame_len);

    next = ((uint32_t)rx_offset + 4u + header_len + 3u) & ~3u;
    rx_offset = (uint16_t)(next % RX_RING_SIZE);
    nic_w16(R_CAPR, (uint16_t)(rx_offset - 16));

    return (int)frame_len;
}
