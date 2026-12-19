#ifndef MINIOS_TULIP_H
#define MINIOS_TULIP_H

#include <stdint.h>

/*
 * DEC 21140 "tulip" polled driver.
 *
 * This is the chip Hyper-V emulates for a first generation VM when you add a
 * "Legacy Network Adapter" instead of the synthetic "Network Adapter" (the
 * synthetic one lives on VMBus and needs Hyper-V integration services, which
 * a bare-metal kernel does not have).
 */
#define TL_VENDOR_ID 0x1011u
#define TL_DEV_21140 0x0009u
#define TL_DEV_21142 0x0019u

int tulip_init(uint8_t bus, uint8_t dev, uint8_t func);
int tulip_send(const uint8_t *frame, uint32_t len);
int tulip_poll(uint8_t *out, uint32_t maxlen);
void tulip_get_mac(uint8_t mac[6]);
void tulip_stats(uint32_t *rx, uint32_t *tx, uint32_t *tmo, uint32_t *csr5);

#endif
