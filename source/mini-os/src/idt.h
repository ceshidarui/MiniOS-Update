#ifndef MINIOS_IDT_H
#define MINIOS_IDT_H

#include <stdint.h>

void idt_init(void);
void trap_handler(uint32_t vector);

#endif
