#include "serial.h"
#include "ports.h"

#define COM1_BASE 0x3F8

void serial_init(void)
{
    outb(COM1_BASE + 1, 0x00); /* IER: no interrupts */

    outb(COM1_BASE + 3, 0x80); /* LCR: DLAB = 1 (baud divisor) */
    outb(COM1_BASE + 0, 0x01); /* DLL: divisor 1 -> 115200 baud */
    outb(COM1_BASE + 1, 0x00); /* DLM */

    outb(COM1_BASE + 3, 0x03); /* LCR: 8 data bits, no parity, 1 stop */
    outb(COM1_BASE + 2, 0x07); /* FCR: enable + clear RX/TX FIFOs */
    outb(COM1_BASE + 4, 0x03); /* MCR: DTR + RTS */
}

void serial_putc(char c)
{
    /* LSR bit 5 = THR empty. */
    while ((inb(COM1_BASE + 5) & 0x20) == 0) {
    }
    outb(COM1_BASE + 0, (uint8_t)c);
}

void serial_write(const char *s)
{
    while (*s != '\0') {
        if (*s == '\n') {
            serial_putc('\r');
        }
        serial_putc(*s);
        s++;
    }
}
