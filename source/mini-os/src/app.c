#include "app.h"
#include "fat12.h"
#include "vga.h"
#include "gfx.h"
#include "string.h"
#include "cc.h"
#include "keyboard.h"
#include "ports.h"

/* Context trampoline lives in app.asm. */
extern void app_enter(uint32_t entry, uint32_t stack_top);
extern void app_leave(uint32_t code);

/* pushad layout as seen by syscall_handler(): */
#define R_EDI 0
#define R_ESI 1
#define R_EBP 2
#define R_ESP 3
#define R_EBX 4
#define R_EDX 5
#define R_ECX 6
#define R_EAX 7

static FatWriter g_writer;
static int g_writer_active;
static int g_gfx_active;
static int g_exit_code;

/* Command line handed to the app by the shell ("app X.BIN a b c"). */
#define APP_MAX_ARGS 8
static int g_argc;
static const char *g_argv[APP_MAX_ARGS];

void app_init(void)
{
    g_writer_active = 0;
    g_gfx_active = 0;
    g_exit_code = 0;
}

/* ------------------------------------------------------------------ *
 * Kernel services exposed to applications
 * ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ *
 * Path resolution
 *
 * The FAT layer works on directory clusters (the root directory is
 * cluster 0), but the original app ABI only handed it a bare 8.3 name in
 * the shell's current directory.  These helpers turn an app path such as
 * "/A/B/F.TXT" or "A\\B\\F.TXT" into (parent cluster, final component), so
 * the file syscalls can reach subdirectories.  Every intermediate component
 * must exist and be a directory; the final component is deliberately not
 * looked up, because it may be a file that does not exist yet (create).
 * ------------------------------------------------------------------ */

#define SVC_PATH_MAX 256

static int svc_path_copy(const char *in, char *out, uint32_t outsz)
{
    uint32_t n = 0;

    if (in == 0 || out == 0 || outsz == 0) {
        return -1;
    }
    while (in[n] != '\0') {
        char c = in[n];
        if (c == '\\') {
            c = '/';
        }
        if (n + 1 >= outsz) {
            return -1;
        }
        out[n++] = c;
    }
    out[n] = '\0';
    return 0;
}

/* Resolve the parent directory of the final path component.  On success
 * *out_dir is the parent cluster (0 = root) and out_name holds the final
 * component as a NUL-terminated string (the FAT layer normalises it to 8.3).
 * A path of "/" or "" yields root with an empty name. */
static int svc_resolve_parent(const char *path, uint32_t *out_dir,
                              char *out_name, uint32_t name_sz)
{
    static char buf[SVC_PATH_MAX];
    uint32_t cur;
    const char *p;

    if (out_dir == 0 || out_name == 0 || name_sz == 0) {
        return -1;
    }
    out_name[0] = '\0';
    if (svc_path_copy(path, buf, sizeof(buf)) != 0) {
        return -1;
    }

    cur = (buf[0] == '/') ? 0u : fat_current()->current_directory;
    p = buf;
    if (*p == '/') {
        p++;
    }

    while (*p != '\0') {
        const char *next = p;
        const char *seg;
        uint32_t seg_len;
        char seg_buf[64];

        while (*next != '\0' && *next != '/') {
            next++;
        }
        seg = p;
        seg_len = (uint32_t)(next - p);
        p = (*next == '/') ? next + 1 : next;

        if (seg_len == 0) {
            continue;                       /* repeated slashes */
        }
        if (seg_len == 1 && seg[0] == '.') {
            continue;
        }
        if (seg_len == 2 && seg[0] == '.' && seg[1] == '.') {
            if (cur != 0) {
                FatDirEntry parent;
                uint32_t idx;
                if (fat_find_entry(cur, "..", &parent, &idx) != 0) {
                    return -1;
                }
                cur = parent.cluster_low;
            }
            continue;
        }

        if (seg_len >= sizeof(seg_buf)) {
            return -1;
        }
        memcpy(seg_buf, seg, seg_len);
        seg_buf[seg_len] = '\0';

        if (*p == '\0') {
            /* Final component: hand it back without requiring it to exist. */
            if (seg_len + 1 > name_sz) {
                return -1;
            }
            memcpy(out_name, seg_buf, seg_len + 1);
            *out_dir = cur;
            return 0;
        }

        /* Intermediate component: must be an existing directory. */
        {
            FatDirEntry entry;
            uint32_t idx;
            if (fat_find_entry(cur, seg_buf, &entry, &idx) != 0) {
                return -1;
            }
            if ((entry.attributes & FAT_ATTR_DIRECTORY) == 0) {
                return -1;
            }
            cur = entry.cluster_low;
        }
    }

    /* No component at all ("/" or ""): root, empty name. */
    *out_dir = 0;
    out_name[0] = '\0';
    return 0;
}

/* Resolve a path that must name an existing directory, returning its cluster. */
static int svc_resolve_dir(const char *path, uint32_t *out_cluster)
{
    uint32_t parent;
    char name[64];
    FatDirEntry entry;
    uint32_t idx;

    if (out_cluster == 0) {
        return -1;
    }
    if (svc_resolve_parent(path, &parent, name, sizeof(name)) != 0) {
        return -1;
    }
    if (name[0] == '\0') {
        *out_cluster = 0;
        return 0;
    }
    if (fat_find_entry(parent, name, &entry, &idx) != 0) {
        return -1;
    }
    if ((entry.attributes & FAT_ATTR_DIRECTORY) == 0) {
        return -1;
    }
    *out_cluster = entry.cluster_low;
    return 0;
}

static int svc_read_at(const char *path, uint32_t offset, void *buf, uint32_t len)
{
    FatDirEntry entry;
    uint32_t index;
    uint32_t dir;
    char name[64];

    if (path == 0 || buf == 0 || len == 0) {
        return -1;
    }
    if (svc_resolve_parent(path, &dir, name, sizeof(name)) != 0 ||
        name[0] == '\0') {
        return -1;
    }
    if (fat_find_entry(dir, name, &entry, &index) != 0) {
        return -1;
    }
    if (entry.attributes & FAT_ATTR_DIRECTORY) {
        return -1;
    }
    if (offset >= entry.file_size) {
        return 0;
    }
    if (offset + len > entry.file_size) {
        len = entry.file_size - offset;
    }
    if (fat_read_file_at(dir, name, offset, buf, len) != 0) {
        return -2;
    }
    return (int)len;
}

static int svc_size(const char *path)
{
    FatDirEntry entry;
    uint32_t index;
    uint32_t dir;
    char name[64];

    if (path == 0 ||
        svc_resolve_parent(path, &dir, name, sizeof(name)) != 0 ||
        name[0] == '\0' ||
        fat_find_entry(dir, name, &entry, &index) != 0) {
        return -1;
    }
    if (entry.attributes & FAT_ATTR_DIRECTORY) {
        return -1;
    }
    return (int)entry.file_size;
}

static int svc_writer_open(const char *path)
{
    uint32_t dir;
    char name[64];

    /* The app ABI exposes a single global writer (the write syscall carries
     * no handle).  A script may do open("a","w").write(...) without keeping
     * the object or closing it; flush/close any writer still open before
     * opening the next one, otherwise the second open() is rejected and the
     * previous file's buffered tail is lost. */
    if (g_writer_active) {
        g_writer_active = 0;
        fat_writer_close(&g_writer, 1);
    }
    if (svc_resolve_parent(path, &dir, name, sizeof(name)) != 0 ||
        name[0] == '\0') {
        return -1;
    }
    if (fat_writer_open(dir, name, &g_writer) != 0) {
        return -1;
    }
    g_writer_active = 1;
    return 0;
}

static int svc_writer_write(void *buf, uint32_t len)
{
    if (!g_writer_active) {
        return -1;
    }
    if (fat_writer_write(&g_writer, buf, len) != 0) {
        g_writer_active = 0;
        fat_writer_close(&g_writer, 0);
        return -1;
    }
    return 0;
}

static int svc_writer_close(int ok)
{
    int rc;

    if (!g_writer_active) {
        return -1;
    }
    g_writer_active = 0;
    rc = fat_writer_close(&g_writer, ok ? 1 : 0);
    return rc == 0 ? 0 : -1;
}

/* ------------------------------------------------------------------ *
 * Directory services (syscalls 0x13-0x17)
 * ------------------------------------------------------------------ */

static int svc_mkdir(const char *path)
{
    uint32_t dir;
    char name[64];

    if (svc_resolve_parent(path, &dir, name, sizeof(name)) != 0 ||
        name[0] == '\0') {
        return -1;
    }
    return fat_make_directory(dir, name) == 0 ? 0 : -1;
}

typedef struct {
    char *buf;
    uint32_t cap;
    uint32_t used;
} SvListCtx;

static int svc_list_callback(const FatDirEntry *entry, uint32_t index, void *ctx)
{
    SvListCtx *c = (SvListCtx *)ctx;
    char disp[13];
    uint32_t n = 0;
    uint32_t i;

    (void)index;
    if ((uint8_t)entry->name[0] == 0x00 || (uint8_t)entry->name[0] == 0xE5) {
        return 0;                       /* free slot / deleted entry */
    }
    if (entry->name[0] == '.') {
        return 0;                       /* "." and ".." */
    }
    if (entry->name[0] == ' ') {
        return 0;                       /* empty/malformed primary name */
    }
    for (i = 0; i < 8 && entry->name[i] != ' '; i++) {
        disp[n++] = entry->name[i];
    }
    if (entry->extension[0] != ' ') {
        disp[n++] = '.';
        for (i = 0; i < 3 && entry->extension[i] != ' '; i++) {
            disp[n++] = entry->extension[i];
        }
    }
    disp[n++] = '\n';

    if (c->used + n > c->cap) {
        return 1;                       /* buffer full: stop enumeration */
    }
    memcpy(c->buf + c->used, disp, n);
    c->used += n;
    return 0;
}

static int svc_listdir(const char *path, char *buf, uint32_t bufsize)
{
    uint32_t cluster;
    SvListCtx ctx;

    if (buf == 0 || bufsize == 0) {
        return -1;
    }
    if (svc_resolve_dir(path, &cluster) != 0) {
        return -1;
    }
    ctx.buf = buf;
    ctx.cap = bufsize;
    ctx.used = 0;
    if (fat_dir_foreach(cluster, svc_list_callback, &ctx) != 0 &&
        ctx.used == 0) {
        return -1;
    }
    return (int)ctx.used;
}

static int svc_unlink(const char *path)
{
    uint32_t dir;
    char name[64];

    if (svc_resolve_parent(path, &dir, name, sizeof(name)) != 0 ||
        name[0] == '\0') {
        return -1;
    }
    return fat_delete_file(dir, name) == 0 ? 0 : -1;
}

static int svc_rmdir(const char *path)
{
    uint32_t dir;
    char name[64];

    if (svc_resolve_parent(path, &dir, name, sizeof(name)) != 0 ||
        name[0] == '\0') {
        return -1;
    }
    return fat_remove_directory(dir, name) == 0 ? 0 : -1;
}

static int svc_stat(const char *path, uint32_t *out)
{
    uint32_t dir;
    char name[64];
    FatDirEntry entry;
    uint32_t index;

    if (out == 0) {
        return -1;
    }
    if (svc_resolve_parent(path, &dir, name, sizeof(name)) != 0 ||
        name[0] == '\0') {
        return -1;
    }
    if (fat_find_entry(dir, name, &entry, &index) != 0) {
        return -1;
    }
    out[0] = (entry.attributes & FAT_ATTR_DIRECTORY) ? 0x4000u : 0x8000u;
    out[1] = entry.file_size;
    out[2] = entry.attributes;
    return 0;
}

/* RDTSC delay calibrated once against PIT channel 2.  Assuming 1 GHz made
   GFX.BIN's 2.5 s pause last ~1 s and sped up SOUND.BIN on real CPUs.  We
   calibrate at boot because SOUND.BIN owns PIT channel 2 while it plays. */
static uint64_t tsc_per_ms = 1000000ull;

static uint64_t rdtsc_now(void)
{
    uint32_t lo;
    uint32_t hi;

    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

void app_sleep_init(void)
{
    uint8_t p61;
    uint16_t count;
    uint64_t start;
    uint64_t end;
    uint32_t spins;

    p61 = inb(0x61);
    count = (uint16_t)((1193182u * 16u + 500u) / 1000u); /* 16 ms */

    outb(0x61, (uint8_t)(p61 & ~0x01u));       /* gate channel 2 off */
    outb(0x43, 0xB0);                          /* ch2, lobyte/hibyte, mode 0 */
    outb(0x42, (uint8_t)(count & 0xFFu));
    outb(0x42, (uint8_t)(count >> 8));
    start = rdtsc_now();
    outb(0x61, (uint8_t)((p61 & ~0x02u) | 0x01u)); /* gate on, speaker off */

    spins = 0;
    while ((inb(0x61) & 0x20u) == 0 && spins < 50000000u) {
        spins++;
    }
    end = rdtsc_now();
    outb(0x61, p61);

    if (spins < 50000000u && end > start) {
        uint64_t rate = (end - start) >> 4;

        if (rate >= 10000ull) {
            tsc_per_ms = rate;
        }
    }
}

static void svc_sleep(uint32_t ms)
{
    uint64_t start;
    uint64_t target;

    if (ms == 0) {
        return;
    }
    start = rdtsc_now();
    target = start + (uint64_t)ms * tsc_per_ms;
    while (rdtsc_now() < target) {
        __asm__ volatile("pause");
    }
}

void syscall_handler(uint32_t *r)
{
    uint32_t fn = r[R_EAX];
    uint32_t a1 = r[R_EBX];
    uint32_t a2 = r[R_ECX];
    uint32_t a3 = r[R_EDX];
    uint32_t a4 = r[R_ESI];

    switch (fn) {
    case 0x00: /* ping */
        r[R_EAX] = MOS_APP_MAGIC;
        break;

    case 0x01: { /* write(ptr, len) */
        const char *p = (const char *)a1;
        uint32_t i;

        if (p != 0) {
            for (i = 0; i < a2; i++) {
                vga_putc(p[i]);
            }
        }
        r[R_EAX] = 0;
        break;
    }

    case 0x02: /* exit(code) -- never returns */
        g_exit_code = (int)a1;
        app_leave(a1);
        r[R_EAX] = 0; /* not reached */
        break;

    case 0x03: /* read_at(name, offset, buf, len) */
        r[R_EAX] = (uint32_t)svc_read_at((const char *)a1, a2, (void *)a3, a4);
        break;

    case 0x04: /* size(name) */
        r[R_EAX] = (uint32_t)svc_size((const char *)a1);
        break;

    case 0x05: /* writer_open(name) */
        r[R_EAX] = (uint32_t)svc_writer_open((const char *)a1);
        break;

    case 0x06: /* writer_write(buf, len) */
        r[R_EAX] = (uint32_t)svc_writer_write((void *)a1, a2);
        break;

    case 0x07: /* writer_close(ok) */
        r[R_EAX] = (uint32_t)svc_writer_close((int)a1);
        break;

    case 0x08: /* cls */
        vga_clear();
        r[R_EAX] = 0;
        break;

    case 0x09: /* putc */
        vga_putc((char)a1);
        r[R_EAX] = 0;
        break;

    case 0x0A: /* gfx_mode(w, h) */
        if (gfx_available() &&
            gfx_set_mode((int)a1, (int)a2) == 0) {
            g_gfx_active = 1;
            r[R_EAX] = 0;
        } else {
            r[R_EAX] = (uint32_t)-1;
        }
        break;

    case 0x0B: /* gfx_pixel(x, y, rgb) */
        if (g_gfx_active) {
            gfx_pixel((int)a1, (int)a2, a3);
        }
        r[R_EAX] = 0;
        break;

    case 0x0C: /* gfx_clear(rgb) */
        if (g_gfx_active) {
            gfx_clear(a1);
        }
        r[R_EAX] = 0;
        break;

    case 0x0D: /* gfx_text() */
        if (g_gfx_active) {
            gfx_restore_text();
            g_gfx_active = 0;
        }
        r[R_EAX] = 0;
        break;

    case 0x0E: /* sleep(ms) */
        svc_sleep(a1);
        r[R_EAX] = 0;
        break;

    case 0x0F: /* argc() */
        r[R_EAX] = (uint32_t)g_argc;
        break;

    case 0x10: /* argv(index) */
        if ((int)a1 >= 0 && (int)a1 < g_argc) {
            r[R_EAX] = (uint32_t)g_argv[a1];
        } else {
            r[R_EAX] = 0;
        }
        break;

    case 0x11: /* getchar() -> blocks until a key, returns the char */
        r[R_EAX] = (uint32_t)keyboard_getchar();
        break;

    case 0x12: /* poll_char() -> char, or -1 when nothing is pending */
        r[R_EAX] = (uint32_t)keyboard_poll_char();
        break;

    case 0x13: /* mkdir(path) -> 0, or negative */
        r[R_EAX] = (uint32_t)svc_mkdir((const char *)a1);
        break;

    case 0x14: /* listdir(path, buf, bufsize) -> bytes written ('\n'
                * separated), or -1 on error */
        r[R_EAX] = (uint32_t)svc_listdir((const char *)a1, (char *)a2, a3);
        break;

    case 0x15: /* unlink(path) -> 0, or negative (file only) */
        r[R_EAX] = (uint32_t)svc_unlink((const char *)a1);
        break;

    case 0x16: /* rmdir(path) -> 0, or negative (empty directory only) */
        r[R_EAX] = (uint32_t)svc_rmdir((const char *)a1);
        break;

    case 0x17: /* stat(path, out[3]) -> 0/-1; out: mode, size, attr */
        r[R_EAX] = (uint32_t)svc_stat((const char *)a1, (uint32_t *)a2);
        break;

    default:
        r[R_EAX] = (uint32_t)-1;
        break;
    }
}

/* ------------------------------------------------------------------ *
 * Loader
 * ------------------------------------------------------------------ */

static int app_run_impl(const char *filename)
{
    FatDirEntry entry;
    uint32_t index;
    uint32_t dir;
    uint32_t size;
    uint32_t bytes = 0;
    uint32_t clear_len;

    if (filename == 0 || filename[0] == '\0') {
        return -1;
    }
    dir = fat_current()->current_directory;
    if (fat_find_entry(dir, filename, &entry, &index) != 0) {
        return -1;
    }
    if (entry.attributes & FAT_ATTR_DIRECTORY) {
        return -1;
    }
    size = entry.file_size;
    if (size == 0 || size > APP_MAX_SIZE) {
        return -2;
    }

    /* Wipe the whole application area.  The image itself is PROGBITS only,
       so a large .bss (static buffers) is not part of the file and has to be
       zeroed here.  The last 128 KiB below the stack top is left alone so the
       app stack is not trashed. */
    clear_len = APP_STACK_TOP - APP_LOAD_ADDR - 0x20000u;
    (void)size;
    memset((void *)APP_LOAD_ADDR, 0, clear_len);

    if (fat_read_file(dir, filename, (char *)APP_LOAD_ADDR,
                      APP_MAX_SIZE, &bytes) != 0 || bytes != size) {
        return -3;
    }

    /* A compiled cc bytecode image is interpreted by the kernel cc engine,
     * not jumped to as native machine code. */
    if (size >= 8 &&
        memcmp((const void *)APP_LOAD_ADDR, CC_BIN_MAGIC, 8) == 0) {
        int cc_rc;

        cc_rc = cc_run_snapshot((const unsigned char *)APP_LOAD_ADDR, size);
        if (g_gfx_active) {
            gfx_restore_text();
            g_gfx_active = 0;
        }
        return cc_rc;
    }

    g_writer_active = 0;
    g_gfx_active = 0;
    g_exit_code = 0;
    app_enter(APP_LOAD_ADDR, APP_STACK_TOP);

    /* The app is gone.  A writer left open by a script that never called
     * close() still holds successfully written data in its buffer; flush and
     * keep that file (ok=1) instead of deleting it.  A failed write already
     * closed/discarded the writer and cleared g_writer_active. */
    if (g_writer_active) {
        g_writer_active = 0;
        fat_writer_close(&g_writer, 1);
    }
    if (g_gfx_active) {
        gfx_restore_text();
        g_gfx_active = 0;
    }
    return g_exit_code;
}
int app_run(const char *filename)
{
    g_argc = 0;
    return app_run_impl(filename);
}

int app_run_argv(const char *filename, int argc, const char **argv)
{
    int i;

    if (argc < 0) {
        argc = 0;
    }
    if (argc > APP_MAX_ARGS) {
        argc = APP_MAX_ARGS;
    }
    for (i = 0; i < argc; i++) {
        g_argv[i] = (argv != 0) ? argv[i] : 0;
    }
    g_argc = argc;
    return app_run_impl(filename);
}
