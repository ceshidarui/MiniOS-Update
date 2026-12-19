/*
 * capp.c -- a MiniOS application written in C and compiled to MYAPP.BIN.
 *
 * Build (host side):
 *   gcc -m32 -ffreestanding -nostdlib -fno-pic -fno-pie \
 *       -mno-sse -mno-mmx -mno-80387 -Os -T apps.ld -o capp.elf capp.c
 *   objcopy -O binary capp.elf MYAPP.BIN
 *
 * Rules that matter:
 *   - no libc at all: no printf, no malloc, no strings.h
 *   - the entry point must be _start, and returning from it exits the app
 *   - no SSE/MMX/x87: the kernel never enables them, so their use faults
 *   - the image is linked at 0x340000 (APP_LOAD_ADDR)
 */

#define SYS_PING       0
#define SYS_WRITE      1
#define SYS_EXIT       2
#define SYS_READ_AT    3
#define SYS_SIZE       4
#define SYS_WRITER_OPEN 5
#define SYS_WRITER_WRITE 6
#define SYS_WRITER_CLOSE 7

#define MOS_APP_MAGIC 0x334D4F53u

static int sys4(int fn, unsigned a, unsigned b, unsigned c)
{
    int ret;

    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(fn), "b"(a), "c"(b), "d"(c)
                     : "memory");
    return ret;
}

/* read_at needs four arguments, so the length goes in ESI. */
static int sys_read_at(unsigned name, unsigned offset, unsigned buf,
                       unsigned len)
{
    int ret;

    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(SYS_READ_AT), "b"(name), "c"(offset),
                       "d"(buf), "S"(len)
                     : "memory");
    return ret;
}

/* gcc may emit calls to these even in freestanding mode. */
void *memset(void *dst, int value, unsigned len)
{
    unsigned char *p = (unsigned char *)dst;

    while (len--) {
        *p++ = (unsigned char)value;
    }
    return dst;
}

void *memcpy(void *dst, const void *src, unsigned len)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;

    while (len--) {
        *d++ = *s++;
    }
    return dst;
}

static unsigned c_strlen(const char *s)
{
    unsigned n = 0;

    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static void print(const char *s)
{
    sys4(SYS_WRITE, (unsigned)s, c_strlen(s), 0);
}

static void print_num(int value)
{
    char buf[12];
    int i = 12;
    unsigned v = (unsigned)value;

    if (value < 0) {
        print("-");
        v = (unsigned)(-value);
    }
    if (v == 0) {
        buf[--i] = '0';
    }
    while (v != 0) {
        buf[--i] = (char)('0' + (v % 10));
        v /= 10;
    }
    sys4(SYS_WRITE, (unsigned)&buf[i], (unsigned)(12 - i), 0);
}

/* Sum 1..n with a real compiled loop, so this is not the interpreter. */
static int sum_to(int n)
{
    int i;
    int total = 0;

    for (i = 1; i <= n; i++) {
        total += i;
    }
    return total;
}

static char file_buf[64];

void _start(void)
{
    int size;

    if (sys4(SYS_PING, 0, 0, 0) != (int)MOS_APP_MAGIC) {
        print("CAPP: no MiniOS kernel behind int 0x80.\r\n");
        return;
    }

    print("=== CAPP.BIN: built from C by gcc -m32 ===\r\n");
    print("compiled loop: sum 1..100 = ");
    print_num(sum_to(100));
    print("\r\n");

    size = sys4(SYS_SIZE, (unsigned)"HELLO.TXT", 0, 0);
    print("HELLO.TXT size = ");
    print_num(size);
    print("\r\n");

    if (size > 0 && size < (int)sizeof(file_buf)) {
        int got = sys_read_at((unsigned)"HELLO.TXT", 0,
                              (unsigned)file_buf, sizeof(file_buf));
        if (got > 0) {
            print("file content: ");
            sys4(SYS_WRITE, (unsigned)file_buf, (unsigned)got, 0);
        }
    }

    if (sys4(SYS_WRITER_OPEN, (unsigned)"CAPPOUT.TXT", 0, 0) == 0) {
        const char *msg = "written by a C-compiled app\r\n";
        sys4(SYS_WRITER_WRITE, (unsigned)msg, c_strlen(msg), 0);
        sys4(SYS_WRITER_CLOSE, 1, 0, 0);
        print("wrote CAPPOUT.TXT\r\n");
    }

    print("=== CAPP.BIN: returning from _start ===\r\n");
}
