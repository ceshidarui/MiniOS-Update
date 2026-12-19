#ifndef MINIOS_NIC_H
#define MINIOS_NIC_H

#include <stdint.h>

/*
 * Network interface abstraction.  The first supported card is the
 * Realtek RTL8139 (QEMU "-device rtl8139"); a DEC 21140/tulip driver is
 * added later for the Hyper-V Gen1 legacy NIC.  The protocol stack in
 * net.c only depends on this interface.
 */

/* Detect and initialise the NIC. Returns 0 on success, -1 if absent. */
int nic_init(void);

/* Send one complete Ethernet frame (including header). 0 on success. */
int nic_send(const uint8_t *frame, uint32_t len);

/*
 * Poll for one received frame. Copies up to maxlen bytes into out and
 * returns the frame length, or 0 when no frame is available.
 */
int nic_poll(uint8_t *out, uint32_t maxlen);

void nic_get_mac(uint8_t mac[6]);
const char *nic_name(void);
int nic_present(void);
void nic_debug_stats(void);

#endif
