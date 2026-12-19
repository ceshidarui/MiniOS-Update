#include <stdio.h>
#include <string.h>
#include <stdint.h>
#define static
#include "acpi.c"
#undef static

static int run(const uint8_t *b, int n, const char *name, int expect)
{
    int got = aml_s5_typ(b, (uint32_t)n);
    printf("%-28s expect=%d got=%d %s\n", name, expect, got, got == expect ? "OK" : "FAIL");
    return got == expect;
}

int main(void)
{
    int ok = 1;
    /* Name(_S5_, Package(2){0x0A 0x05, 0x0A 0x00}) */
    uint8_t pkg[] = {0x08,'_','S','5','_',0x12,0x06,0x02,0x0A,0x05,0x0A,0x00};
    ok &= run(pkg, sizeof(pkg), "byte 5 (typical S5)", 5);

    /* WordPrefix value 3 */
    uint8_t word[] = {0x08,'_','S','5','_',0x12,0x08,0x02,0x0B,0x03,0x00,0x0A,0x00,0x00};
    ok &= run(word, sizeof(word), "word 3", 3);

    /* QEMU style: package {0,0} -> small constant Zero */
    uint8_t zero[] = {0x08,'_','S','5','_',0x12,0x06,0x02,0x00,0x00,0x0A,0x00};
    ok &= run(zero, sizeof(zero), "zero (QEMU)", 0);

    /* no _S5 at all */
    uint8_t none[] = {0x08,'_','S','3','_',0x12,0x06,0x02,0x0A,0x03,0x0A,0x00};
    ok &= run(none, sizeof(none), "no _S5 (only _S3)", -1);

    /* truncated package right after the name */
    uint8_t trunc[] = {0x08,'_','S','5','_',0x12};
    ok &= run(trunc, sizeof(trunc), "truncated", -1);

    puts(ok ? "ALL AML TESTS PASSED" : "AML TESTS FAILED");
    return ok ? 0 : 1;
}
