#include "tulip.h"
#include "pci.h"
#include "ports.h"
#include "string.h"
#include "serial.h"

/*
 * DEC 21140 / 21143 "tulip" polled driver.
 *
 * Register layout: 16 CSRs, each 32 bit, at byte offset (csr << 3).  The card
 * may expose them in I/O space (BAR1 on QEMU's model, and on the Hyper-V Gen1
 * legacy adapter) or in memory space, so both paths are implemented.
 *
 * Descriptor: 4 little-endian dwords (status, control, buf1, buf2), stride
 * 16 bytes unless CSR0.DSL says otherwise.  This driver keeps DSL = 0.
 *
 * The chip needs a "setup frame" describing the 16 perfect filter entries
 * before it will receive unicast traffic; we send our own MAC plus broadcast
 * and also enable promiscuous mode (CSR6.PR) so nothing is filtered out.
 */

#define CSR(n) ((n) << 3)

#define CSR0  0
#define CSR1  1
#define CSR2  2
#define CSR3  3
#define CSR4  4
#define CSR5  5
#define CSR6  6
#define CSR7  7
#define CSR9  9

#define CSR0_SWR   0x00000001u
#define CSR5_RI    0x00000040u
#define CSR5_TI    0x00000001u
/* bit0 is HP (hash/perfect filter) on the 21143; the original label HBD is
   kept so the Hyper-V-tuned mode word does not drift. */
#define CSR6_HBD   0x00000001u
#define CSR6_SR    0x00000002u
#define CSR6_PR    0x00000040u
#define CSR6_FD    0x00000200u   /* full duplex */
#define CSR6_ST    0x00002000u
#define CSR6_SF    0x00200000u   /* store and forward: send only whole frames */
#define CSR6_MBO   0x02000000u   /* 21143 "must be one" bit25 */

#define CSR9_SR    0x00000800u /* serial ROM select */
#define CSR9_SR_CS 0x00000001u
#define CSR9_SR_SK 0x00000002u
#define CSR9_SR_DI 0x00000004u
#define CSR9_SR_DO 0x00000008u

#define RDES0_OWN  0x80000000u
#define RDES0_FL_SHIFT 16
#define RDES0_FL_MASK  0x3fffu
#define RDES1_RER  0x02000000u

#define TDES0_OWN  0x80000000u
#define TDES1_TER  0x02000000u
#define TDES1_SET  0x08000000u
#define TDES1_FS   0x20000000u
#define TDES1_LS   0x40000000u

#define RX_DESC 6
#define TX_DESC 2
#define RX_BUF_SIZE 1600
#define TX_BUF_SIZE 1600

typedef struct {
    volatile uint32_t status;
    volatile uint32_t control;
    volatile uint32_t buf1;
    volatile uint32_t buf2;
} TulipDesc;

static TulipDesc rx_ring[RX_DESC] __attribute__((aligned(16)));
static TulipDesc tx_ring[TX_DESC] __attribute__((aligned(16)));
static uint8_t rx_buf[RX_DESC][RX_BUF_SIZE] __attribute__((aligned(16)));
static uint8_t tx_buf[TX_DESC][TX_BUF_SIZE] __attribute__((aligned(16)));

static uint16_t tl_io;
static volatile uint32_t *tl_mem;
static int tl_ready;
static uint8_t tl_mac[6];
static int rx_next;
static int tx_next;

static uint32_t tl_read(int csr)
{
    if (tl_io != 0) {
        return inl((uint16_t)(tl_io + CSR(csr)));
    }
    return tl_mem[csr * 2];
}

static void tl_write(int csr, uint32_t value)
{
    if (tl_io != 0) {
        outl((uint16_t)(tl_io + CSR(csr)), value);
        return;
    }
    tl_mem[csr * 2] = value;
}

static void tl_pause(uint32_t loops)
{
    while (loops-- > 0) {
        __asm__ volatile("pause");
    }
}

/* ---- serial EEPROM (93C46) ------------------------------------------- */

static void ee_pins(uint32_t cs, uint32_t sk, uint32_t di)
{
    tl_write(CSR9, CSR9_SR | (cs ? CSR9_SR_CS : 0) |
                     (sk ? CSR9_SR_SK : 0) | (di ? CSR9_SR_DI : 0));
}

static void ee_clock(uint32_t di)
{
    ee_pins(1, 1, di);
    tl_pause(20);
    ee_pins(1, 0, di);
    tl_pause(20);
}

static int ee_read_bit(void)
{
    uint32_t value;

    ee_pins(1, 1, 0);
    tl_pause(20);
    value = tl_read(CSR9);
    ee_pins(1, 0, 0);
    tl_pause(20);
    return (value & CSR9_SR_DO) != 0;
}

/* read one 16 bit word of the 64 word EEPROM */
static uint16_t ee_read_word(int address)
{
    uint16_t word = 0;
    int i;

    ee_pins(0, 1, 0); /* deselect */
    tl_pause(20);
    ee_pins(1, 1, 0);
    tl_pause(20);

    /* start bits 0,1 then the READ opcode (10) then 6 address bits */
    ee_clock(0);
    ee_clock(1);
    ee_clock(1);
    ee_clock(0);
    for (i = 5; i >= 0; i--) {
        ee_clock((uint32_t)((address >> i) & 1));
    }

    for (i = 0; i < 16; i++) {
        word = (uint16_t)((word << 1) | (ee_read_bit() ? 1 : 0));
    }

    ee_pins(1, 0, 0);
    tl_pause(20);
    ee_pins(0, 0, 0);
    tl_pause(20);
    return word;
}

static void tl_read_mac(void)
{
    int i;

    for (i = 0; i < 3; i++) {
        uint16_t word = ee_read_word(i);

        tl_mac[i * 2] = (uint8_t)(word & 0xFF);
        tl_mac[i * 2 + 1] = (uint8_t)(word >> 8);
    }

    /* all zeroes or all ones means the EEPROM protocol failed */
    if ((tl_mac[0] | tl_mac[1] | tl_mac[2] | tl_mac[3] | tl_mac[4] |
         tl_mac[5]) == 0 ||
        (tl_mac[0] & tl_mac[1] & tl_mac[2] & tl_mac[3] & tl_mac[4] &
         tl_mac[5]) == 0xFF) {
        static const uint8_t fallback[6] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };

        memcpy(tl_mac, fallback, 6);
        serial_write("[tulip] EEPROM read failed, using fallback MAC\n");
    }
}

/* ---- descriptors ------------------------------------------------------ */

static uint32_t st_rx_frames;
static uint32_t st_tx_frames;
static uint32_t st_tx_timeouts;
static uint32_t st_last_csr5;

static void rx_arm(int index)
{
    uint32_t control = (uint32_t)RX_BUF_SIZE;

    if (index == RX_DESC - 1) {
        control |= RDES1_RER;
    }
    rx_ring[index].buf1 = (uint32_t)rx_buf[index];
    rx_ring[index].buf2 = 0;
    rx_ring[index].control = control;
    rx_ring[index].status = RDES0_OWN;
}

static int tx_wait(int index)
{
    int spin;

    for (spin = 0; spin < 2000000; spin++) {
        if ((tx_ring[index].status & TDES0_OWN) == 0) {
            return 0;
        }
        tl_pause(4);
    }
    return -1;
}

static int tl_setup_filter(void)
{
    static uint8_t setup[192];
    uint32_t control;
    int i;

    memset(setup, 0, sizeof(setup));
    setup[0] = tl_mac[0];
    setup[1] = tl_mac[1];
    setup[4] = tl_mac[2];
    setup[5] = tl_mac[3];
    setup[8] = tl_mac[4];
    setup[9] = tl_mac[5];
    /* second entry: broadcast */
    for (i = 0; i < 6; i++) {
        setup[12 + i] = 0xFF;
    }

    if (tx_wait(0) != 0) {
        return -1;
    }
    memcpy(tx_buf[0], setup, sizeof(setup));
    tx_ring[0].buf1 = (uint32_t)tx_buf[0];
    tx_ring[0].buf2 = 0;
    control = (uint32_t)sizeof(setup) | TDES1_SET;
    if (TX_DESC == 1) {
        control |= TDES1_TER;
    }
    tx_ring[0].control = control;
    tx_ring[0].status = TDES0_OWN;

    tl_write(CSR1, 0x00000001u); /* transmit poll demand */
    return tx_wait(0);
}

static void tl_dump32(uint32_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    int b;
    for (b = 28; b >= 0; b -= 4) {
        serial_putc(hex[(v >> b) & 0xF]);
    }
}

/* Dump CSR5 and both Tx descriptors to the serial debug log.  Used when a
   send stalls so the next real-machine boot can tell a stuck Tx process apart
   from a dropped descriptor or a bus error. */
static void tl_dump_state(const char *tag)
{
    serial_write("[tulip] ");
    serial_write(tag);
    serial_write(" CSR5=");
    tl_dump32(tl_read(CSR5));
    serial_write(" CSR6=");
    tl_dump32(tl_read(CSR6));
    serial_write(" d0 s=");
    tl_dump32(tx_ring[0].status);
    serial_write(" c=");
    tl_dump32(tx_ring[0].control);
    serial_write(" d1 s=");
    tl_dump32(tx_ring[1].status);
    serial_write(" c=");
    tl_dump32(tx_ring[1].control);
    serial_write("\n");
}

/* ---- public API ------------------------------------------------------- */

static uint8_t tl_bus = 0xFF;
static uint8_t tl_dev;
static uint8_t tl_func;

/* Bring the controller up from a (soft) reset: program the rings, start
   Tx/Rx and send the setup frame.  Also used to recover when a transmit
   descriptor is left owned by the NIC forever.  Hyper-V's emulated 21140
   occasionally suspends the transmit process without a pending poll
   demand; after that every send would fail silently in tx_wait(). */
static int tl_hw_init(void)
{
    uint32_t i;
    int spin;

    tl_ready = 0;

    /* soft reset, then bus mode: little endian descriptors, DSL = 0.
       SWR self-clears once the reset completes; poll for that instead of
       burning a fixed delay, so we never re-program the chip mid-reset. */
    tl_write(CSR0, CSR0_SWR);
    for (spin = 0; spin < 1000000; spin++) {
        if ((tl_read(CSR0) & CSR0_SWR) == 0) {
            break;
        }
        tl_pause(10);
    }
    tl_write(CSR0, 0x00000000u);

    /* polled operation: mask every interrupt */
    tl_write(CSR7, 0x00000000u);

    /* clear stale status bits by writing ones */
    tl_write(CSR5, 0xFFFFFFFFu);

    for (i = 0; i < RX_DESC; i++) {
        rx_arm((int)i);
    }
    for (i = 0; i < TX_DESC; i++) {
        tx_ring[i].status = 0;
        tx_ring[i].control = 0;
        tx_ring[i].buf1 = 0;
        tx_ring[i].buf2 = 0;
    }
    rx_next = 0;
    tx_next = 1 % TX_DESC;

    tl_write(CSR3, (uint32_t)rx_ring);
    tl_write(CSR4, (uint32_t)tx_ring);

    tl_read_mac();

    /* start Tx so the setup frame can go out, then enable Rx */
    /* HBD: no heartbeat check (21140 in 10BaseT mode likes to "fail" it and
       drop the link).  FD + SF: Hyper-V's emulated 21140 only hands a frame to
       the wire once the whole thing is in the FIFO; without SF the small
       DHCP frames never leave.  QEMU's model ignores these bits, which is why
       it worked there and not here. */
    tl_write(CSR6, CSR6_HBD | CSR6_ST | CSR6_SR | CSR6_PR | CSR6_FD |
                    CSR6_SF | CSR6_MBO);

    if (tl_setup_filter() != 0) {
        serial_write("[tulip] setup frame timeout\n");
    }

    tl_ready = 1;
    return 0;
}

int tulip_init(uint8_t bus, uint8_t dev, uint8_t func)
{
    uint32_t bar0 = pci_read32(bus, dev, func, 0x10);
    uint32_t bar1 = pci_read32(bus, dev, func, 0x14);

    pci_enable_device(bus, dev, func);

    tl_io = 0;
    tl_mem = 0;
    if (bar0 & 0x1u) {
        tl_io = (uint16_t)(bar0 & ~0x3u);
    } else if (bar1 & 0x1u) {
        tl_io = (uint16_t)(bar1 & ~0x3u);
    } else if (bar0 & ~0xFu) {
        tl_mem = (volatile uint32_t *)(bar0 & ~0xFu);
    } else {
        return -1;
    }

    tl_bus = bus;
    tl_dev = dev;
    tl_func = func;

    serial_write("[tulip] BAR0 ");
    serial_write("ok\n");

    return tl_hw_init();
}

void tulip_stats(uint32_t *rx, uint32_t *tx, uint32_t *tmo, uint32_t *csr5)
{
    if (rx) *rx = st_rx_frames;
    if (tx) *tx = st_tx_frames;
    if (tmo) *tmo = st_tx_timeouts;
    if (csr5) *csr5 = st_last_csr5;
}

int tulip_send(const uint8_t *frame, uint32_t len)
{
    int attempt;

    if (!tl_ready || frame == 0 || len == 0 || len > TX_BUF_SIZE) {
        return -1;
    }

    for (attempt = 0; attempt < 3; attempt++) {
        int index = tx_next;
        uint32_t control;

        if (tx_wait(index) != 0) {
            /* The NIC still owns this descriptor.  Kick the transmit
               process with a poll demand first; if it is really stuck,
               reset the whole controller and try again. */
            tl_write(CSR1, 0x00000001u);
            if (tx_wait(index) != 0) {
                st_tx_timeouts++;
                tl_dump_state("tx stuck");
                serial_write("[tulip] tx stuck, resetting controller\n");
                tl_hw_init();
                continue;
            }
        }

        memcpy(tx_buf[index], frame, len);
        tx_ring[index].buf1 = (uint32_t)tx_buf[index];
        tx_ring[index].buf2 = 0;
        control = len | TDES1_FS | TDES1_LS;
        if (index == TX_DESC - 1) {
            control |= TDES1_TER;
        }
        tx_ring[index].control = control;
        tx_ring[index].status = TDES0_OWN;

        tl_write(CSR1, 0x00000001u);

        if (tx_wait(index) != 0) {
            /* One more poll demand before declaring this frame lost. */
            tl_write(CSR1, 0x00000001u);
        }
        if (tx_wait(index) != 0) {
            serial_write("[tulip] tx timeout, desc ");
            serial_putc((char)('0' + index));
            tl_dump_state("tx timeout");
            serial_write(", resetting controller\n");
            st_tx_timeouts++;
            tl_hw_init();
            continue;
        }
        st_tx_frames++;
        tx_next = (index + 1) % TX_DESC;
        return 0;
    }
    return -1;
}

int tulip_poll(uint8_t *out, uint32_t maxlen)
{
    int index = rx_next;
    uint32_t status;
    uint32_t length;

    if (!tl_ready) {
        return 0;
    }

    st_last_csr5 = tl_read(CSR5);
    status = rx_ring[index].status;
    if (status & RDES0_OWN) {
        return 0;
    }

    length = (status >> RDES0_FL_SHIFT) & RDES0_FL_MASK;
    if (length < 18) {
        rx_arm(index);
        rx_next = (index + 1) % RX_DESC;
        return 0;
    }
    length -= 4; /* the reported length includes the 4 byte CRC */

    if (length > maxlen) {
        length = maxlen;
    }
    memcpy(out, rx_buf[index], length);

    st_rx_frames++;
    rx_arm(index);
    rx_next = (index + 1) % RX_DESC;
    return (int)length;
}

void tulip_get_mac(uint8_t mac[6])
{
    memcpy(mac, tl_mac, 6);
}
