#include "system.h"
#include "acpi.h"
#include "lang.h"
#include "ports.h"
#include "vga.h"

static void wait_keyboard_input_ready(void)
{
    for (int i = 0; i < 100000; i++) {
        if ((inb(0x64) & 0x02) == 0) {
            return;
        }
    }
}

void system_reboot(void)
{
    __asm__ volatile("cli");

    vga_set_color(0x0C);
    vga_writeln("!!! TRAP OCCURRED, REBOOTING !!!");
    vga_set_color(0x07);

    /* Give the VGA text buffer a brief moment to become visible. */
    for (volatile int delay = 0; delay < 300000000; delay++) {
    }

    wait_keyboard_input_ready();
    outb(0x64, 0xFE);

    for (;;) {
        __asm__ volatile("hlt");
    }
}

static void put_hex4(uint32_t v)
{
    static const char hexdig[] = "0123456789ABCDEF";
    char buf[5];
    int i;

    for (i = 3; i >= 0; i--) {
        buf[i] = hexdig[v & 0xF];
        v >>= 4;
    }
    buf[4] = '\0';
    vga_write(buf);
}

static void put_dec(uint32_t v)
{
    char buf[12];
    int i = 0;

    if (v == 0) {
        vga_write("0");
        return;
    }
    while (v > 0 && i < (int)sizeof(buf) - 1) {
        buf[i++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (i > 0) {
        char c[2];

        c[0] = buf[--i];
        c[1] = '\0';
        vga_write(c);
    }
}

/*
 * Power off through ACPI S5.
 *
 * The register is not at a fixed port: the FADT says where PM1a_CNT lives and
 * the DSDT says which SLP_TYP means S5.  0x604 is only QEMU's choice; Hyper-V
 * (and real firmware) put it somewhere else, which is why the old hard-coded
 * write looked like it did nothing.
 */
void system_shutdown(void)
{
    AcpiPower p;
    int have = (acpi_power(&p) == 0);
    uint8_t tried[3];
    int tried_n = 0;
    int i;

    vga_writeln(tr("Shutting down via ACPI S5...",
                   "正在通过 ACPI S5 关机……"));

    if (have) {
        vga_write(tr("PM1a_CNT = 0x", "PM1a_CNT = 0x"));
        put_hex4(p.pm1a_cnt);
        if (p.have_s5) {
            vga_write(tr(", SLP_TYP = ", "，SLP_TYP = "));
            put_dec(p.s5_typ);
            tried[tried_n++] = p.s5_typ;
        } else {
            vga_write(tr(", no \\_S5 in DSDT", "，DSDT 里没有 \\_S5"));
        }
        vga_writeln("");

        /*
         * SLP_TYP values are firmware-specific.  Write the one the DSDT gave
         * us first; if the machine is still running a moment later, retry with
         * the two values that occur in practice (5 on most firmware, 0 on
         * QEMU).  Duplicates are skipped.
         */
        {
            uint8_t cand[3];
            int cand_n = 0;

            if (p.have_s5) {
                cand[cand_n++] = p.s5_typ;
            }
            cand[cand_n++] = 5;
            cand[cand_n++] = 0;

            for (i = 0; i < cand_n; i++) {
                uint16_t val = (uint16_t)(((uint16_t)cand[i] << 10) | 0x2000);
                int dup = 0;
                int j;

                for (j = 0; j < tried_n; j++) {
                    if (tried[j] == cand[i]) {
                        dup = 1;
                    }
                }
                if (dup) {
                    continue;
                }
                tried[tried_n++] = cand[i];

                outw(p.pm1a_cnt, val);
                if (p.pm1b_cnt != 0) {
                    outw(p.pm1b_cnt, val);
                }
                for (volatile int d = 0; d < 20000000; d++) {
                }
            }
        }
    } else {
        vga_writeln(tr("No ACPI FADT found; trying the legacy QEMU port.",
                       "没有找到 ACPI FADT，改试旧版 QEMU 端口。"));
    }

    /* Last resort: the fixed port QEMU used to answer on. */
    outw(0x604, 0x2000);
    for (volatile int d = 0; d < 5000000; d++) {
    }
    outw(0x604, 0x3400);
    for (volatile int d = 0; d < 5000000; d++) {
    }

    vga_writeln(tr("exit: the firmware did not power off; halted.",
                   "exit：固件没有执行关机，已停机。"));
    for (;;) {
        __asm__ volatile("hlt");
    }
}
