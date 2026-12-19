#include "idt.h"
#include "system.h"
#include "vga.h"
#include "serial.h"

extern uint32_t idt_stub_table[256];

typedef struct __attribute__((packed)) {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t zero;
    uint8_t type_attributes;
    uint16_t offset_high;
} IdtEntry;

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint32_t base;
} IdtPointer;

static IdtEntry idt_table[256];

void idt_init(void)
{
    for (uint32_t vector = 0; vector < 256; vector++) {
        uint32_t address = idt_stub_table[vector];

        idt_table[vector].offset_low = (uint16_t)(address & 0xFFFF);
        idt_table[vector].selector = 0x08;
        idt_table[vector].zero = 0;
        idt_table[vector].type_attributes = 0x8E;
        idt_table[vector].offset_high = (uint16_t)(address >> 16);
    }

    IdtPointer pointer;
    pointer.limit = (uint16_t)(sizeof(idt_table) - 1);
    pointer.base = (uint32_t)idt_table;

    __asm__ volatile("lidt %0" : : "m"(pointer));
}

void trap_handler(uint32_t vector)
{
    char buf[32];
    int n = 0;
    int i;

    buf[n++] = 'T';
    buf[n++] = 'R';
    buf[n++] = 'A';
    buf[n++] = 'P';
    buf[n++] = ' ';
    if (vector >= 10) {
        buf[n++] = (char)('0' + vector / 10);
        vector %= 10;
    }
    buf[n++] = (char)('0' + vector);
    buf[n++] = '\n';
    buf[n] = '\0';
    for (i = 0; i < n; i++) {
        vga_putc(buf[i]);
        serial_write((const char[]){buf[i], 0});
    }
    system_reboot();
}
