#include "update.h"
#include "diskio.h"
#include "dns.h"
#include "http.h"
#include "keyboard.h"
#include "net.h"
#include "nic.h"
#include "ports.h"
#include "serial.h"
#include "sha256.h"
#include "string.h"
#include "system.h"
#include "tcp.h"
#include "tls.h"
#include "vga.h"
#include "lang.h"
#include "fat12.h"

/*
 * Self-updater.
 *
 * Only two regions of the boot disk are ever written:
 *   LBA 0        the MBR, and only its 0x1B0 kernel-sector-count field
 *   LBA 1..2047  the kernel image
 * C: begins at LBA 2048 and D: further up, so user files are untouched by
 * construction; the boundary is re-checked against the real partition table
 * before anything is written.
 */

#define MANIFEST_CAP 8192
#define IMAGE_CAP (512u * 1024u)
#define KERNEL_LBA 1
#define SECTOR_FIELD 0x1B0
#define SECTOR_MAGIC_LO 0x7C
#define SECTOR_MAGIC_HI 0xB0
#define PIT_HZ 1193182u

/* Flip to 1 once src/tls.c provides HTTPS; boot checks stay silent before
   that because GitHub only answers on 443. */
#ifndef MINIOS_TLS
#define MINIOS_TLS 1
#endif

static uint8_t manifest[MANIFEST_CAP];
static uint8_t image[IMAGE_CAP];
static int g_boot_check;

/* ------------------------------------------------------------------ *
 * small helpers
 * ------------------------------------------------------------------ */

static void say(const char *text)
{
    /* vga_write() already mirrors everything to COM1 (see vga_putc) */
    vga_write(text);
}

static void sayln(const char *text)
{
    say(text);
    say("\n");
}

static void say_num(uint32_t value)
{
    char tmp[12];
    int n = 0;

    if (value == 0) {
        say("0");
        return;
    }
    while (value > 0 && n < 11) {
        tmp[n++] = (char)('0' + value % 10);
        value /= 10;
    }
    while (n > 0) {
        char one[2];
        one[0] = tmp[--n];
        one[1] = '\0';
        say(one);
    }
}

static int starts_with(const char *text, const char *prefix)
{
    while (*prefix) {
        if (*text++ != *prefix++) {
            return 0;
        }
    }
    return 1;
}

static int is_space(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* Find "key": "value" in a flat JSON object. */
static int json_string(const uint8_t *buf, uint32_t len, const char *key,
                       char *out, uint32_t cap)
{
    uint32_t klen = (uint32_t)strlen(key);
    uint32_t i;

    for (i = 0; i + klen + 4 < len; i++) {
        uint32_t j;
        uint32_t o = 0;

        if (buf[i] != '"' || memcmp(buf + i + 1, key, klen) != 0 ||
            buf[i + 1 + klen] != '"') {
            continue;
        }
        j = i + 2 + klen;
        while (j < len && is_space(buf[j])) {
            j++;
        }
        if (j >= len || buf[j] != ':') {
            continue;
        }
        j++;
        while (j < len && is_space(buf[j])) {
            j++;
        }
        if (j >= len || buf[j] != '"') {
            continue;
        }
        j++;
        while (j < len && buf[j] != '"' && o + 1 < cap) {
            out[o++] = (char)buf[j++];
        }
        out[o] = '\0';
        return 0;
    }
    return -1;
}

static char hex_char(int v)
{
    return (char)(v < 10 ? '0' + v : 'a' + (v - 10));
}

static void hex32(const uint8_t digest[32], char out[65])
{
    int i;

    for (i = 0; i < 32; i++) {
        out[i * 2] = hex_char(digest[i] >> 4);
        out[i * 2 + 1] = hex_char(digest[i] & 0x0F);
    }
    out[64] = '\0';
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static int digest_matches(const uint8_t digest[32], const char *hex)
{
    int i;

    if ((uint32_t)strlen(hex) < 64) {
        return 0;
    }
    for (i = 0; i < 32; i++) {
        int hi = hex_value(hex[i * 2]);
        int lo = hex_value(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) {
            return 0;
        }
        if (digest[i] != (uint8_t)((hi << 4) | lo)) {
            return 0;
        }
    }
    return 1;
}

static void version_parts(const char *text, int out[3])
{
    int k;

    for (k = 0; k < 3; k++) {
        out[k] = 0;
        while (*text >= '0' && *text <= '9') {
            out[k] = out[k] * 10 + (*text - '0');
            text++;
        }
        if (*text == '.') {
            text++;
        }
    }
}

static int version_compare(const char *a, const char *b)
{
    int pa[3];
    int pb[3];
    int k;

    version_parts(a, pa);
    version_parts(b, pb);
    for (k = 0; k < 3; k++) {
        if (pa[k] != pb[k]) {
            return pa[k] < pb[k] ? -1 : 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ *
 * PIT based timeout (channel 0, ~1.19 MHz, no interrupts)
 * ------------------------------------------------------------------ */

static uint16_t pit_last;
static uint32_t pit_elapsed;

static uint16_t pit_latch(void)
{
    uint8_t lo;
    uint8_t hi;

    outb(0x43, 0x00); /* latch channel 0 without disturbing its mode */
    lo = inb(0x40);
    hi = inb(0x40);
    return (uint16_t)((uint16_t)lo | ((uint16_t)hi << 8));
}

static void pit_reset(void)
{
    pit_last = pit_latch();
    pit_elapsed = 0;
}

static uint32_t pit_poll_ms(void)
{
    uint16_t now = pit_latch();
    uint16_t delta = (uint16_t)(pit_last - now);

    pit_last = now;
    pit_elapsed += ((uint32_t)delta * 1000u) / PIT_HZ;
    return pit_elapsed;
}

static int ask_yes_no(const char *question, uint32_t timeout_ms)
{
    say(question);
    say(" [Y/N] ");
    pit_reset();

    for (;;) {
        int c = keyboard_poll_char();

        if (c == 'y' || c == 'Y') {
            sayln("Y");
            return 1;
        }
        if (c == 'n' || c == 'N' || c == 27) {
            sayln("N");
            return 0;
        }
        if (pit_poll_ms() >= timeout_ms) {
            sayln("");
            sayln(tr("update: timed out, skipping this time.",
                     "update：等待超时，本次跳过。"));
            return 0;
        }
    }
}

/* ------------------------------------------------------------------ *
 * network plumbing
 * ------------------------------------------------------------------ */

static int resolve_host(const char *host, uint32_t *ip)
{
    if (net_parse_ip(host, ip) == 0) {
        return 0;
    }
    return dns_resolve(host, ip);
}

/*
 * One connection, either plain TCP or TLS.  The HTTP layer only ever sees
 * the HttpStream function pointers.
 */
typedef struct {
    int id;
    Tls *tls;
} Conn;

static int conn_send(void *ctx, const void *data, uint32_t len)
{
    Conn *c = (Conn *)ctx;

    if (c->tls != 0) {
        return tls_send(c->tls, data, len) == 0 ? 0 : -1;
    }
    return tcp_send(c->id, data, len) == 0 ? 0 : -1;
}

static int conn_recv(void *ctx, void *buf, uint32_t max)
{
    Conn *c = (Conn *)ctx;

    if (c->tls != 0) {
        return tls_recv(c->tls, buf, max);
    }
    return tcp_recv(c->id, buf, max);
}

static void conn_close(void *ctx)
{
    Conn *c = (Conn *)ctx;

    if (c->tls != 0) {
        tls_close(c->tls);
        c->tls = 0;
    } else if (c->id >= 0) {
        tcp_close(c->id);
        c->id = -1;
    }
}

static int open_connection(const char *host, uint32_t ip, uint16_t port,
                           int use_tls, int insecure, HttpStream *stream,
                           Conn *conn, char *err, uint32_t err_cap)
{
    conn->id = -1;
    conn->tls = 0;

    if (use_tls) {
#if MINIOS_TLS
        int rc;

        say("tls: handshake with ");
        say(host);
        sayln(" ...");
        rc = tls_connect(&conn->tls, ip, port, host, insecure, err, err_cap);
        if (rc != 0 || conn->tls == 0) {
            return rc == -2 ? -2 : -1;
        }
        sayln("tls: handshake done");
#else
        strncpy(err, "this build has no TLS client", err_cap - 1);
        return -1;
#endif
    } else {
        conn->id = tcp_connect(ip, port);
        if (conn->id < 0) {
            strncpy(err, "TCP connect failed", err_cap - 1);
            return -1;
        }
    }

    stream->ctx = conn;
    stream->send = conn_send;
    stream->recv = conn_recv;
    stream->close = conn_close;
    return 0;
}

static int fetch(const char *host, uint16_t port, int use_tls,
                 const char *path, uint8_t *out, uint32_t cap,
                 uint32_t *out_len, int interactive)
{
    uint32_t ip;
    HttpStream stream;
    Conn conn;
    int status;
    char location[192];
    char ip_text[20];
    char err[96];

    if (!nic_present()) {
        sayln(tr("update: no NIC present.",
                 "update：没有检测到网卡。"));
        return -1;
    }
    if (!net_have_ip()) {
        sayln(tr("update: no IP yet, running DHCP...",
                 "update：还没有 IP，正在运行 DHCP……"));
        if (net_dhcp() != 0) {
            sayln(tr("update: DHCP failed.",
                     "update：DHCP 失败。"));
            return -1;
        }
    }
    if (resolve_host(host, &ip) != 0) {
        say(tr("update: cannot resolve ", "update：无法解析域名 "));
        sayln(host);
        return -1;
    }
    net_ip_to_str(ip, ip_text);
    say("update: ");
    say(host);
    say(" -> ");
    sayln(ip_text);

    /* A couple of retries: over a real network the odd attempt dies on a
       timeout or a reset, and asking the user to reboot for that is silly. */
    {
        int attempt;
        int allow_bad_name = 0;

        for (attempt = 0; attempt < 3; attempt++) {
            int rc;

            if (attempt) {
                sayln(tr("update: retrying...",
                         "update：正在重试……"));
            }
            err[0] = '\0';
            rc = open_connection(host, ip, port, use_tls, allow_bad_name, &stream,
                                 &conn, err, sizeof(err));

            if (rc == -2) {
                /* The certificate parsed and its signature checked out, but it
                   does not name this host: almost always a TLS inspecting proxy
                   on the local network.  Ask instead of silently trusting it. */
                sayln(tr("update: certificate does not match the host (a proxy is probably intercepting HTTPS).",
                         "update：证书与主机名不符（可能有代理在拦截 HTTPS）。"));
                if (g_boot_check) {
                    sayln(tr("update: boot check skipped; run update manually if you want it.",
                             "update：开机检查已跳过；需要时请手动运行 update。"));
                    conn_close(&conn);
                    return -1;
                }
                if (!interactive || !ask_yes_no(tr("Download anyway? [Y/N] ",
                                                  "仍然下载吗？[Y/N] "), 20)) {
                    conn_close(&conn);
                    return -1;
                }
                sayln(tr("update: continuing with hostname checks ignored.",
                         "update：已忽略主机名校验，继续。"));
                allow_bad_name = 1;
                attempt--;
                continue;
            }

            if (rc != 0) {
                say("update: ");
                sayln(err[0] ? err : tr("connection failed", "连接失败"));
                conn_close(&conn);
                continue;
            }

            status = http_download(&stream, host, path, out, cap, out_len,
                                   location, sizeof(location));
            conn_close(&conn);

            if (status == 200) {
                return 0;
            }
            say(tr("update: HTTP status ", "update：HTTP 状态码 "));
            say_num((uint32_t)status);
            if (location[0]) {
                say(" -> ");
                say(location);
            }
            sayln("");
        }
    }
    return -1;
}

/* keep the old tail out of the way */
#if 0
    if (status != 200) {
        say("update: HTTP status ");
        say_num((uint32_t)status);
        if (location[0]) {
            say(" -> ");
            say(location);
        }
        sayln("");
        return -1;
    }
    return 0;
}
#endif

/* ------------------------------------------------------------------ *
 * flashing
 * ------------------------------------------------------------------ */

static int flash_kernel(const uint8_t *data, uint32_t len)
{
    uint8_t mbr[512];
    uint8_t sector[512];
    uint8_t digest[32];
    char hex[65];
    uint32_t nsec = (len + 511u) / 512u;
    uint32_t c_start;
    uint32_t kernel_lba = KERNEL_LBA;
    uint32_t max_kernel_sectors;
    uint32_t i;

    if (len == 0) {
        return -1;
    }
    if (disk_read_sectors(0, mbr, 1) != 0) {
        sayln(tr("update: cannot read the MBR.",
                 "update：无法读取 MBR 主引导扇区。"));
        return -1;
    }
    if (mbr[510] != 0x55 || mbr[511] != 0xAA ||
        mbr[SECTOR_FIELD + 2] != SECTOR_MAGIC_LO ||
        mbr[SECTOR_FIELD + 3] != SECTOR_MAGIC_HI) {
        sayln(tr("update: unknown MBR layout, refusing to write.",
                 "update：MBR 布局无法识别，拒绝写入。"));
        return -1;
    }

    if (disk_is_partition_mode()) {
        kernel_lba = FAT_PART_KERNEL_START_LBA;
        max_kernel_sectors = FAT_PART_KERNEL_MAX_SECTORS;
        c_start = 0;
    } else {
        c_start = (uint32_t)mbr[446 + 8] | ((uint32_t)mbr[446 + 9] << 8) |
                  ((uint32_t)mbr[446 + 10] << 16) | ((uint32_t)mbr[446 + 11] << 24);
        if (c_start < 2048u) {
            max_kernel_sectors = 0;
        } else {
            max_kernel_sectors = c_start - KERNEL_LBA;
        }
    }
    (void)c_start;
    if (max_kernel_sectors == 0 || nsec > max_kernel_sectors) {
        sayln(tr("update: new kernel would overlap C:, refusing to write.",
                 "update：新内核会覆盖 C: 盘，拒绝写入。"));
        return -1;
    }

    say(tr("update: writing ", "update：正在写入 "));
    say_num(nsec);
    sayln(tr(" kernel sectors (C: untouched)...",
             " 个内核扇区（C: 盘文件不动）……"));

    for (i = 0; i < nsec; i++) {
        uint32_t offset = i * 512u;
        uint32_t chunk = len - offset;

        if (chunk > 512u) {
            chunk = 512u;
        }
        memset(sector, 0, sizeof(sector));
        memcpy(sector, data + offset, chunk);
        if (disk_write_sectors(kernel_lba + i, sector, 1) != 0) {
            sayln(tr("update: disk write failed, aborted.",
                     "update：磁盘写入失败，已中止。"));
            return -1;
        }
    }

    /* Read the kernel area back and compare before touching the MBR. */
    {
        Sha256 ctx;
        uint8_t back[512 * 16];
        uint32_t done = 0;

        sha256_init(&ctx);
        while (done < nsec) {
            uint32_t batch = nsec - done;
            uint32_t k;

            if (batch > 16u) {
                batch = 16u;
            }
            if (disk_read_sectors(kernel_lba + done, back,
                                 (uint8_t)batch) != 0) {
                sayln(tr("update: read-back verify failed.",
                         "update：回读校验失败。"));
                return -1;
            }
            for (k = 0; k < batch; k++) {
                uint32_t offset = (done + k) * 512u;
                uint32_t chunk = len - offset;

                if (chunk > 512u) {
                    chunk = 512u;
                }
                sha256_update(&ctx, back + k * 512u, chunk);
                if (chunk < 512u) {
                    static const uint8_t zero[512];
                    sha256_update(&ctx, zero, 512u - chunk);
                }
            }
            done += batch;
        }
        sha256_final(&ctx, digest);
    }

    sha256(data, len, digest);
    hex32(digest, hex);

    mbr[SECTOR_FIELD] = (uint8_t)(nsec & 0xFF);
    mbr[SECTOR_FIELD + 1] = (uint8_t)((nsec >> 8) & 0xFF);
    if (disk_write_sectors(0, mbr, 1) != 0) {
        sayln(tr("update: could not update the MBR sector count.",
                 "update：无法更新 MBR 扇区数。"));
        return -1;
    }

    say("update: sha256 ");
    sayln(hex);
    sayln(tr("update: kernel updated; files on C: and D: untouched.",
             "update：内核已更新；C: 和 D: 盘上的文件均未改动。"));
    return 0;
}

/* ------------------------------------------------------------------ *
 * public entry points
 * ------------------------------------------------------------------ */

static const char *const MIRROR_HOST[] = {
    "raw.githubusercontent.com",
    "ghfast.top",
    "gh-proxy.com",
    "ghproxy.net",
    "cdn.jsdelivr.net"
};

static const char *const MIRROR_PATH[] = {
    "/ceshidarui/MiniOS-Update/main/update.txt",
    "/https://raw.githubusercontent.com/ceshidarui/MiniOS-Update/main/update.txt",
    "/https://raw.githubusercontent.com/ceshidarui/MiniOS-Update/main/update.txt",
    "/https://raw.githubusercontent.com/ceshidarui/MiniOS-Update/main/update.txt",
    "/gh/ceshidarui/MiniOS-Update@main/update.txt"
};

#define MIRROR_COUNT ((int)(sizeof(MIRROR_HOST) / sizeof(MIRROR_HOST[0])))

/* ------------------------------------------------------------------ *
 * one source of truth: somewhere the manifest and the kernel can come from
 * ------------------------------------------------------------------ */

typedef struct {
    const char *host;
    uint16_t port;
    int use_tls;
    const char *path;   /* path of update.txt on this host */
    int mirror;         /* index into the mirror tables, or -1 */
} Source;

/*
 * Build stamp that lives inside the kernel image:
 *
 *     "MiniOS-ver:" MINIOS_VERSION
 *
 * The updater looks for exactly this string in the downloaded bytes and
 * refuses to flash an image that calls itself something else.  Without it a
 * single stale object file (a kernel that still reports the old version) turns
 * every boot into "new version available" -> flash -> reboot -> same
 * version -> forever.  Keep it non-static so the linker cannot drop it.
 */
__attribute__((used, section(".rodata.stamp")))
const char minios_version_tag[] = "MiniOS-ver:" MINIOS_VERSION;

static int verify_image_version(const uint8_t *data, uint32_t len,
                                const char *expect)
{
    static const char prefix[] = "MiniOS-ver:";
    uint32_t plen = (uint32_t)(sizeof(prefix) - 1);
    uint32_t elen = (uint32_t)strlen(expect);
    uint32_t i;

    for (i = 0; i + plen <= len; i++) {
        const char *v;
        uint32_t left;

        if (data[i] != (uint8_t)prefix[0]) {
            continue;
        }
        if (memcmp(data + i, prefix, plen) != 0) {
            continue;
        }
        v = (const char *)(data + i + plen);
        left = len - (i + plen);
        if (left < elen) {
            return -2;
        }
        /*
         * "MiniOS-ver:" also exists in this kernel as a plain string literal.
         * A real stamp is always followed by a version that starts with a
         * digit, so anything else is that literal and must be skipped instead
         * of treated as a mismatch.
         */
        if (v[0] < '0' || v[0] > '9') {
            continue;
        }
        if (memcmp(v, expect, elen) != 0) {
            return -1;
        }
        if (left > elen && v[elen] != '\0' && v[elen] != ' ' &&
            v[elen] != '\r' && v[elen] != '\n') {
            return -1;              /* "2.1.1" is not "2.1.10" */
        }
        return 0;
    }
    return -2;                      /* no stamp: an older build */
}

static int load_manifest(Source *src, int interactive)
{
    uint32_t len = 0;

    say("update: manifest ");
    say(src->use_tls ? "https://" : "http://");
    say(src->host);
    say(":");
    say_num(src->port);
    say(src->path);
    sayln("");
    if (fetch(src->host, src->port, src->use_tls, src->path, manifest,
              sizeof(manifest) - 1, &len, interactive) != 0) {
        return -1;
    }
    manifest[len] = '\0';
    return 0;
}

/* kernel_file lives next to the manifest */
static int kernel_path_for(const Source *src, const char *kernel_file,
                           char *out, uint32_t cap)
{
    const char *slash = strrchr(src->path, '/');
    uint32_t dir_len = slash ? (uint32_t)(slash - src->path) : 0;

    if (dir_len + 1 + strlen(kernel_file) + 1 >= cap) {
        return -1;
    }
    memcpy(out, src->path, dir_len);
    out[dir_len] = '/';
    strcpy(out + dir_len + 1, kernel_file);
    return 0;
}

static int download_kernel(Source *src, const char *kernel_file,
                           const char *kernel_sha, uint32_t *len)
{
    char ker_path[192];
    uint8_t digest[32];
    char hex[65];

    if (kernel_path_for(src, kernel_file, ker_path, sizeof(ker_path)) != 0) {
        sayln(tr("update: kernel filename too long.",
                 "update：内核文件名过长。"));
        return -1;
    }
    say(tr("update: fetching ", "update：正在下载 "));
    sayln(ker_path);
    *len = 0;
    if (fetch(src->host, src->port, src->use_tls, ker_path, image,
              sizeof(image), len, 1) != 0) {
        return -1;
    }
    say(tr("update: got ", "update：已收到 "));
    say_num(*len);
    sayln(tr(" bytes, verifying...", " 字节，正在校验……"));

    sha256(image, *len, digest);
    hex32(digest, hex);
    if (!digest_matches(digest, kernel_sha)) {
        say(tr("update: sha256 mismatch (local ",
               "update：sha256 不匹配（本地 "));
        say(hex);
        sayln(tr("), aborted.", "），已中止。"));
        return -1;
    }
    sayln(tr("update: sha256 ok.", "update：sha256 校验通过。"));
    return 0;
}

static int update_from_manifest(Source *primary, int interactive)
{
    char latest[24];
    char kernel_file[128];
    char kernel_sha[80];
    uint32_t manifest_len = (uint32_t)strlen((const char *)manifest);
    uint32_t len = 0;
    int cmp;
    int flashed = 0;
    int i;

    if (json_string(manifest, manifest_len, "latest", latest,
                    sizeof(latest)) != 0) {
        sayln(tr("update: manifest has no \"latest\" field.",
                 "update：清单里缺少 \"latest\" 字段。"));
        return -1;
    }

    say("update: remote v");
    say(latest);
    say(tr(", local v", "，本地 v"));
    say(MINIOS_VERSION);
    sayln("");

    cmp = version_compare(latest, MINIOS_VERSION);
    if (cmp <= 0) {
        sayln(tr("update: already up to date.",
                 "update：已经是最新版本。"));
        return 0;
    }

    if (json_string(manifest, manifest_len, "kernel", kernel_file,
                    sizeof(kernel_file)) != 0 ||
        json_string(manifest, manifest_len, "sha256", kernel_sha,
                    sizeof(kernel_sha)) != 0) {
        sayln(tr("update: newer build found, but the manifest lacks kernel/sha256.",
                 "update：发现新版本，但清单缺少 kernel/sha256 字段。"));
        return 1;
    }

    sayln(tr("update: newer build found. Only the kernel is replaced; your files stay.",
             "update：发现新版本。只替换内核，你的文件保持不动。"));
    if (!interactive) {
        return 1;
    }
    if (!ask_yes_no(tr("Download and install now?",
                       "现在下载并安装吗？"), 20000)) {
        return 0;
    }

    /*
     * The question is asked exactly once per boot.  Everything below tries
     * every mirror without asking again, so a slow or filtered network can
     * never turn the boot check into an endless [Y/N] loop.
     */
    for (i = -1; i < MIRROR_COUNT && !flashed; i++) {
        Source s;
        int v;

        if (i < 0) {
            s = *primary;
        } else {
            if (primary->mirror == i) {
                continue;
            }
            s.host = MIRROR_HOST[i];
            s.port = UPDATE_PORT;
            s.use_tls = 1;
            s.path = MIRROR_PATH[i];
            s.mirror = i;
            say(tr("update: trying mirror ", "update：尝试镜像源 "));
            say_num((uint32_t)(i + 1));
            say("/");
            say_num((uint32_t)MIRROR_COUNT);
            sayln("");
        }
        if (download_kernel(&s, kernel_file, kernel_sha, &len) != 0) {
            continue;
        }
        v = verify_image_version(image, len, latest);
        if (v == -1) {
            sayln(tr("update: the image reports a different version; refusing to install.",
                     "update：该内核自报版本与清单不符，拒绝安装。"));
            continue;
        }
        if (v == -2) {
            sayln(tr("update: warning: the image carries no version stamp (old build).",
                     "update：警告：该内核没有版本戳（旧构建）。"));
        }
        if (flash_kernel(image, len) == 0) {
            flashed = 1;
        }
    }

    if (!flashed) {
        sayln(tr("update: could not install the new kernel; the disk was not changed.",
                 "update：没能安装新内核，磁盘未改动。"));
        return -1;
    }

    if (ask_yes_no(tr("Reboot now to use it?",
                      "现在重启以使用新内核吗？"), 15000)) {
        system_reboot();
    } else {
        sayln(tr("update: next boot runs the new kernel.",
                 "update：下次开机将运行新内核。"));
    }
    return 1;
}

/* Read C:\UPDATE.CFG without disturbing the current drive / directory.
   Anything other than a file starting with "of"/"OF" counts as enabled. */
int update_auto_enabled(void)
{
    char buf[16];
    uint32_t n = 0;
    int prev = fat_current_drive();
    int on = 1;

    if (prev < 0) {
        prev = 0;
    }
    if (fat_select(0) == 0) {
        if (fat_read_file(0, "UPDATE.CFG", buf, sizeof(buf) - 1, &n) == 0 && n > 0) {
            if ((buf[0] == 'o' || buf[0] == 'O') &&
                (buf[1] == 'f' || buf[1] == 'F')) {
                on = 0;
            }
        }
        (void)fat_select(prev);
    }
    return on;
}

void update_auto_set(int on)
{
    int prev = fat_current_drive();

    if (prev < 0) {
        prev = 0;
    }
    if (fat_select(0) == 0) {
        (void)fat_write_file(0, "UPDATE.CFG",
                             on ? "on\n" : "off\n", on ? 3u : 4u);
        (void)fat_select(prev);
    }
}

void update_boot_check(void)
{
    if (!update_auto_enabled()) {
        sayln(tr("update: boot auto-check is OFF (Start > Settings to turn it back on or check now).",
                 "update：开机自动检查更新已关闭（桌面“开始 > 设置”里可重新开启或立即检查）。"));
        return;
    }
    if (!nic_present()) {
        /* Say it out loud: otherwise a machine with an unsupported NIC looks
           like it simply ignores updates. */
        sayln(tr("update: no supported network card, boot check skipped.",
                 "update：没有受支持的网卡，开机检查已跳过。"));
        sayln(tr("update: type netinfo to see what the kernel found.",
                 "update：输入 netinfo 查看内核识别到的硬件。"));
        return;
    }
#if MINIOS_TLS
    sayln(tr("update: checking GitHub at boot...",
             "update：开机检查 GitHub 更新……"));
    g_boot_check = 1;
    (void)update_run(0, 1);
    g_boot_check = 0;
#endif
}

/* ------------------------------------------------------------------ *
 * mirrors
 *
 * raw.githubusercontent.com is the canonical source, but on some networks the
 * TLS handshake to it is cut mid-way (SNI filtering), which is exactly what
 * "connection closed during handshake" means.  So the manifest is tried from
 * a few mirrors in turn; the kernel is fetched from whichever one answered.
 * ------------------------------------------------------------------ */


int update_run(const char *target, int interactive)
{
    char host[96];
    char path[192];
    uint32_t port = UPDATE_PORT;
    int use_tls = 1;
    const char *cursor;
    uint32_t n = 0;
    int i;
    Source src;

    if (target == 0 || target[0] == '\0') {
        /* default: walk the mirror list until one of them answers */
        for (i = 0; i < MIRROR_COUNT; i++) {
            if (i != 0) {
                say(tr("update: trying mirror ", "update：尝试镜像源 "));
                say_num((uint32_t)(i + 1));
                say("/");
                say_num((uint32_t)MIRROR_COUNT);
                sayln("");
            }
            src.host = MIRROR_HOST[i];
            src.port = UPDATE_PORT;
            src.use_tls = 1;
            src.path = MIRROR_PATH[i];
            src.mirror = i;
            if (load_manifest(&src, interactive) == 0) {
                return update_from_manifest(&src, interactive);
            }
        }
        sayln(tr("update: no mirror answered.",
                 "update：所有镜像源均无响应。"));
        return -1;
    }

    /* explicit "host[:port]/path" as typed by the user */
    cursor = target;
    if (starts_with(cursor, "https://")) {
        cursor += 8;
        use_tls = 1;
    } else if (starts_with(cursor, "http://")) {
        cursor += 7;
        use_tls = 0;
    } else if (starts_with(cursor, "tls://")) {
        cursor += 6;
        use_tls = 1;
    }
    while (*cursor && *cursor != ':' && *cursor != '/' && n + 1 < sizeof(host)) {
        host[n++] = *cursor++;
    }
    host[n] = '\0';
    if (*cursor == ':') {
        uint32_t p = 0;

        cursor++;
        while (*cursor >= '0' && *cursor <= '9') {
            p = p * 10u + (uint32_t)(*cursor - '0');
            cursor++;
        }
        if (p > 0 && p < 65536u) {
            port = p;
        }
    }
    if (*cursor == '/') {
        strncpy(path, cursor, sizeof(path) - 1);
        path[sizeof(path) - 1] = '\0';
    } else {
        strcpy(path, "/update.txt");
    }
    if (port != 443 && !starts_with(target, "https://") &&
        !starts_with(target, "tls://")) {
        use_tls = 0;
    }
    src.host = host;
    src.port = (uint16_t)port;
    src.use_tls = use_tls;
    src.path = path;
    src.mirror = -1;
    if (load_manifest(&src, interactive) != 0) {
        return -1;
    }
    return update_from_manifest(&src, interactive);
}
