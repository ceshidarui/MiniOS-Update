#ifndef MINIOS_ACPI_H
#define MINIOS_ACPI_H

#include <stdint.h>

typedef struct {
    uint16_t pm1a_cnt;  /* PM1a control block (I/O port), 0 = not found */
    uint16_t pm1b_cnt;  /* PM1b control block, 0 = not present */
    uint8_t s5_typ;     /* SLP_TYP value for S5, taken from the DSDT */
    int have_s5;        /* 1 when s5_typ came from \_S5 */
} AcpiPower;

/* Locate a table ("FACP", "DSDT", ...) through the RSDT/XSDT. */
uint8_t *acpi_find_table(const char *sig, uint32_t *len_out);

/* Fill in the power-off registers.  Returns 0 when a PM1a block was found. */
int acpi_power(AcpiPower *out);

#endif
