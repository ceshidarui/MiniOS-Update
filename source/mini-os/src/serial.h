#ifndef MINIOS_SERIAL_H
#define MINIOS_SERIAL_H

/*
 * Minimal polling driver for the PC 16550 UART on COM1 (0x3F8).
 * Used as a second debug output so QEMU can log kernel/network traces
 * to a file via "-serial file:...".
 */
void serial_init(void);
void serial_putc(char c);
void serial_write(const char *s);

#endif
