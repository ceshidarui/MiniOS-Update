#include "doubao.h"
#include "http.h"
#include "tcp.h"
#include "dns.h"
#include "net.h"
#include "nic.h"
#include "fat12.h"
#include "string.h"
#include "vga.h"
#include "lang.h"

/*
 * Doubao web chat from the bare metal.
 *
 * Wire format (reverse engineered from the web client, verified against a
 * live account):
 *   POST /chat/completion?<query> HTTP/1.1
 *   Cookie: sessionid=...
 *   {"client_meta":...,"messages":[{"content_block":[{"block_type":10000,
 *     "content":{"text_block":{"text":"..."}}}]}],"option":...,"ext":...}
 * The answer comes back as SSE: every `data:` line is one JSON event, and
 * the incremental assistant text sits in a "text" field.
 */

#define DOUBAO_HOST "www.doubao.com"
#define DOUBAO_PORT 443
#define CFG_NAME    "AI.CFG"

#define BOT_ID "7338286299411103781"
#define FP_VALUE "verify_mlcfw5f7_TPq0YmFD_NrsC_4RuQ_BJPg_M5W7i58I7wV0"

static char build[6144];
static char headers[768];
static char path[896];
static uint8_t reply[24576];

static uint32_t rand_state;

/* ---- tiny helpers ------------------------------------------------ */

static char *put(char *p, const char *s)
{
    while (*s) {
        *p++ = *s++;
    }
    return p;
}

static uint32_t next_rand(void)
{
    if (rand_state == 0) {
        uint32_t lo;
        uint32_t hi;

        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        rand_state = lo ^ (hi * 2654435761u);
        if (rand_state == 0) {
            rand_state = 0x9E3779B9u;
        }
    }
    rand_state ^= rand_state << 13;
    rand_state ^= rand_state >> 17;
    rand_state ^= rand_state << 5;
    return rand_state;
}

static char *put_hex32(char *p)
{
    static const char hex[] = "0123456789abcdef";
    int i;

    for (i = 0; i < 32; i++) {
        *p++ = hex[next_rand() & 15u];
    }
    return p;
}

/* ---- credential --------------------------------------------------- */

static int cfg_read(char *buf, uint32_t cap, uint32_t *out_len)
{
    int saved_drive = fat_current_drive();
    uint32_t saved_dir = fat_current()->current_directory;
    uint32_t len = 0;
    int rc;

    rc = fat_read_file(saved_dir, CFG_NAME, buf, cap - 1, &len);
    if (rc != 0 && saved_drive != 0) {
        /* Also look on C:, the disk people normally boot from. */
        if (fat_select(0) == 0) {
            rc = fat_read_file(fat_current()->current_directory, CFG_NAME,
                               buf, cap - 1, &len);
        }
        fat_select(saved_drive);
    }
    if (rc != 0) {
        return -1;
    }
    buf[len] = '\0';
    *out_len = len;
    return 0;
}

static int extract_session(const char *cfg, uint32_t len, char *out, uint32_t cap)
{
    uint32_t i = 0;
    const char key[] = "sessionid=";
    uint32_t klen = sizeof(key) - 1u;
    uint32_t o = 0;

    while (i + klen < len) {
        uint32_t j = 0;

        while (j < klen && cfg[i + j] == key[j]) {
            j++;
        }
        if (j == klen) {
            i += klen;
            while (i < len && o + 1u < cap &&
                   cfg[i] != '\r' && cfg[i] != '\n' && cfg[i] != ' ' &&
                   cfg[i] != ';') {
                out[o++] = cfg[i++];
            }
            out[o] = '\0';
            return o > 0 ? 0 : -1;
        }
        while (i < len && cfg[i] != '\n') {
            i++;
        }
        i++;
    }
    return -1;
}

int doubao_key_status(void)
{
    char buf[512];
    char sid[384];
    uint32_t len = 0;

    if (cfg_read(buf, sizeof(buf), &len) != 0) {
        return 0;
    }
    return extract_session(buf, len, sid, sizeof(sid)) == 0 ? 1 : 0;
}

int doubao_set_key(const char *sid)
{
    char buf[512];
    char *p = buf;
    int saved_drive = fat_current_drive();
    uint32_t saved_dir = fat_current()->current_directory;
    int rc;

    p = put(p, "sessionid=");
    p = put(p, sid);
    p = put(p, "\n");

    /* Store on C: when it is mounted, so the key follows the system disk
       instead of the directory the user happens to be in. */
    if (saved_drive != 0 && fat_select(0) == 0) {
        rc = fat_write_file(fat_current()->current_directory, CFG_NAME,
                            buf, (uint32_t)(p - buf));
        fat_select(saved_drive);
        return rc;
    }
    (void)saved_dir;
    return fat_write_file(saved_dir, CFG_NAME, buf, (uint32_t)(p - buf));
}

int doubao_clear_key(void)
{
    int saved_drive = fat_current_drive();
    int rc;

    rc = fat_delete_file(fat_current()->current_directory, CFG_NAME);
    if (rc != 0 && saved_drive != 0 && fat_select(0) == 0) {
        rc = fat_delete_file(fat_current()->current_directory, CFG_NAME);
        fat_select(saved_drive);
    }
    return rc;
}

/* ---- JSON output --------------------------------------------------- */

/* Output goes straight to the screen, unless a capture buffer is armed:
   the first SSE event is held back so an echoed copy of the user's own
   question can be dropped instead of printed. */
static char *cap_buf;
static uint32_t cap_len;
static uint32_t cap_cap;
static const char *g_user_text;
static int g_echo_checked;

static void out_char(char c)
{
    if (cap_buf != 0) {
        if (cap_len + 1u < cap_cap) {
            cap_buf[cap_len++] = c;
        }
        return;
    }
    vga_putc(c);
}

static void print_cp(uint32_t cp)
{
    char out[4];

    if (cp < 0x80u) {
        out_char((char)cp);
    } else if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        out_char(out[0]);
        out_char(out[1]);
    } else if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        out_char(out[0]);
        out_char(out[1]);
        out_char(out[2]);
    } else {
        out[0] = (char)(0xF0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (cp & 0x3Fu));
        out_char(out[0]);
        out_char(out[1]);
        out_char(out[2]);
        out_char(out[3]);
    }
}

static int hex4(const char *s, uint32_t n, uint32_t *value)
{
    uint32_t v = 0;
    uint32_t i;

    if (n < 4) {
        return -1;
    }
    for (i = 0; i < 4; i++) {
        int c = s[i];
        int d;

        if (c >= '0' && c <= '9') {
            d = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            d = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            d = c - 'A' + 10;
        } else {
            return -1;
        }
        v = v * 16u + (uint32_t)d;
    }
    *value = v;
    return 0;
}

/* Print a JSON string body (the part after the opening quote). */
static void print_json_string(const char *s, uint32_t n)
{
    uint32_t i = 0;
    uint32_t pending_high = 0;

    while (i < n) {
        char c = s[i];

        if (c == '"') {
            return;
        }
        if (c == '\\' && i + 1 < n) {
            char e = s[i + 1];

            i += 2;
            if (e == 'n') {
                out_char('\n');
            } else if (e == 't') {
                out_char('\t');
            } else if (e == 'r') {
                out_char('\r');
            } else if (e == 'u') {
                uint32_t cp;

                if (hex4(s + i, n - i, &cp) != 0) {
                    out_char('?');
                    continue;
                }
                i += 4;
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    pending_high = cp;
                    continue;
                }
                if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                    if (pending_high) {
                        cp = 0x10000u + ((pending_high - 0xD800u) << 10) +
                             (cp - 0xDC00u);
                        pending_high = 0;
                    } else {
                        out_char('?');
                        continue;
                    }
                } else {
                    pending_high = 0;
                }
                print_cp(cp);
            } else {
                out_char(e);
            }
            continue;
        }
        out_char(c);
        i++;
    }
}

/* Pull the incremental text out of one SSE JSON event and echo it. */
static uint32_t emit_event(const char *j, uint32_t n)
{
    uint32_t i;
    uint32_t shown = 0;

    for (i = 0; i + 8u < n; i++) {
        if (j[i] == '"' && j[i + 1] == 't' && j[i + 2] == 'e' &&
            j[i + 3] == 'x' && j[i + 4] == 't' && j[i + 5] == '"' &&
            j[i + 6] == ':' && j[i + 7] == '"') {
            uint32_t start = i + 8u;
            uint32_t k = start;
            int escaped = 0;

            while (k < n) {
                if (escaped) {
                    escaped = 0;
                } else if (j[k] == '\\') {
                    escaped = 1;
                } else if (j[k] == '"') {
                    break;
                }
                k++;
            }
            if (k <= n) {
                if (!g_echo_checked) {
                    char held[320];
                    uint32_t m;

                    g_echo_checked = 1;
                    cap_buf = held;
                    cap_len = 0;
                    cap_cap = sizeof(held);
                    print_json_string(j + start, k - start);
                    cap_buf = 0;
                    held[cap_len] = '\0';

                    if (g_user_text != 0 &&
                        strcmp(held, g_user_text) == 0) {
                        /* Doubao echoes the question first: drop it. */
                        i = k;
                        continue;
                    }
                    for (m = 0; m < cap_len; m++) {
                        vga_putc(held[m]);
                    }
                    shown = cap_len;
                } else {
                    print_json_string(j + start, k - start);
                    shown = k - start;
                }
            }
            /* Skip past this field so a repeated "text" is not printed
               twice, but keep scanning for the next event payload. */
            i = k;
        }
    }
    return shown;
}


/* A rejection arrives as plain JSON instead of an SSE stream. */
static int body_is_json(const uint8_t *buf, uint32_t len)
{
    uint32_t i;

    for (i = 0; i < len && i < 8u; i++) {
        if (buf[i] == '{') {
            return 1;
        }
        if (buf[i] == 'd') {
            return 0;
        }
        if (buf[i] != '\r' && buf[i] != '\n' && buf[i] != ' ') {
            return 0;
        }
    }
    return 0;
}

static uint32_t find_key_num(const char *b, uint32_t len, const char *key)
{
    uint32_t klen = (uint32_t)strlen(key);
    uint32_t i;

    for (i = 0; i + klen < len; i++) {
        if (memcmp(b + i, key, klen) == 0) {
            uint32_t v = 0;
            uint32_t p = i + klen;

            while (p < len && (b[p] == ' ' || b[p] == ':')) {
                p++;
            }
            while (p < len && b[p] >= '0' && b[p] <= '9') {
                v = v * 10u + (uint32_t)(b[p] - '0');
                p++;
            }
            return v;
        }
    }
    return 0;
}

static void print_key_string(const char *b, uint32_t len, const char *key)
{
    uint32_t klen = (uint32_t)strlen(key);
    uint32_t i;

    for (i = 0; i + klen < len; i++) {
        if (memcmp(b + i, key, klen) == 0) {
            uint32_t p = i + klen;

            while (p < len && (b[p] == ' ' || b[p] == ':')) {
                p++;
            }
            if (p < len && b[p] == '"') {
                print_json_string(b + p + 1, len - p - 1);
            }
            return;
        }
    }
}

/* ---- request ------------------------------------------------------- */

/* ---- conversation state ------------------------------------------- */

#define SESS_NAME "AI.SES"
#define MAX_TURNS 20

/*
 * Doubao does keep server side history: passing conversation_id plus
 * last_section_id in client_meta continues the same thread (verified: the
 * model still knew a name given two turns earlier), and
 * POST /samantha/thread/delete removes it again.  Those two ids and the
 * running message index are all the state we need, kept in C:\AI.SES.
 */
typedef struct {
    char conv[20];
    char sec[20];
    uint32_t index;
    uint32_t turns;
    int valid;
} AiSession;

static uint32_t take_num(const char **pp)
{
    const char *p = *pp;
    uint32_t v = 0;

    while (*p >= '0' && *p <= '9') {
        v = v * 10u + (uint32_t)(*p - '0');
        p++;
    }
    *pp = p;
    return v;
}

static void take_id(const char **pp, char *out, uint32_t cap)
{
    const char *p = *pp;
    uint32_t n = 0;

    while (*p && *p != '|' && *p != '\n' && *p != '\r' && n + 1u < cap) {
        out[n++] = *p++;
    }
    out[n] = '\0';
    if (*p == '|') {
        p++;
    }
    *pp = p;
}

static int file_read_any(const char *name, char *buf, uint32_t cap, uint32_t *out_len)
{
    int saved_drive = fat_current_drive();
    uint32_t saved_dir = fat_current()->current_directory;
    uint32_t len = 0;
    int rc;

    rc = fat_read_file(saved_dir, name, buf, cap - 1, &len);
    if (rc != 0 && saved_drive != 0) {
        if (fat_select(0) == 0) {
            rc = fat_read_file(fat_current()->current_directory, name,
                               buf, cap - 1, &len);
        }
        fat_select(saved_drive);
    }
    if (rc != 0) {
        return -1;
    }
    buf[len] = '\0';
    *out_len = len;
    return 0;
}

static int file_write_system(const char *name, const char *data, uint32_t len)
{
    int saved_drive = fat_current_drive();
    uint32_t saved_dir = fat_current()->current_directory;
    int rc;

    if (saved_drive != 0 && fat_select(0) == 0) {
        rc = fat_write_file(fat_current()->current_directory, name, data, len);
        fat_select(saved_drive);
        return rc;
    }
    return fat_write_file(saved_dir, name, data, len);
}

static int sess_load(AiSession *s)
{
    char buf[128];
    uint32_t len = 0;
    const char *p;

    s->conv[0] = '\0';
    s->sec[0] = '\0';
    s->index = 0;
    s->turns = 0;
    s->valid = 0;

    if (file_read_any(SESS_NAME, buf, sizeof(buf), &len) != 0 || len == 0) {
        return -1;
    }
    p = buf;
    take_id(&p, s->conv, sizeof(s->conv));
    take_id(&p, s->sec, sizeof(s->sec));
    s->index = take_num(&p);
    while (*p == '|') {
        p++;
    }
    s->turns = take_num(&p);
    s->valid = s->conv[0] != '\0';
    return s->valid ? 0 : -1;
}

static int sess_save(const AiSession *s)
{
    char buf[128];
    char *p = buf;

    p = put(p, s->conv);
    *p++ = '|';
    p = put(p, s->sec);
    *p++ = '|';
    {
        char tmp[12];
        int n = 0;
        uint32_t v = s->index;

        if (v == 0) {
            tmp[n++] = '0';
        }
        while (v > 0) {
            tmp[n++] = (char)('0' + (int)(v % 10u));
            v /= 10u;
        }
        while (n > 0) {
            *p++ = tmp[--n];
        }
    }
    *p++ = '|';
    {
        char tmp[12];
        int n = 0;
        uint32_t v = s->turns;

        if (v == 0) {
            tmp[n++] = '0';
        }
        while (v > 0) {
            tmp[n++] = (char)('0' + (int)(v % 10u));
            v /= 10u;
        }
        while (n > 0) {
            *p++ = tmp[--n];
        }
    }
    *p++ = '\n';
    return file_write_system(SESS_NAME, buf, (uint32_t)(p - buf));
}

static void sess_drop(void)
{
    int saved_drive = fat_current_drive();

    fat_delete_file(fat_current()->current_directory, SESS_NAME);
    if (saved_drive != 0 && fat_select(0) == 0) {
        fat_delete_file(fat_current()->current_directory, SESS_NAME);
        fat_select(saved_drive);
    }
}

/* Pull the first value of `"key":` out of a JSON blob. */
static int grab_id(const char *b, uint32_t len, const char *key, char *out, uint32_t cap)
{
    uint32_t klen = (uint32_t)strlen(key);
    uint32_t i;

    out[0] = '\0';
    for (i = 0; i + klen < len; i++) {
        if (memcmp(b + i, key, klen) == 0) {
            uint32_t p = i + klen;
            uint32_t n = 0;

            while (p < len && (b[p] == ' ' || b[p] == ':' || b[p] == '"')) {
                p++;
            }
            while (p < len && b[p] != '"' && b[p] != ',' && b[p] != '}' &&
                   n + 1u < cap) {
                out[n++] = b[p++];
            }
            out[n] = '\0';
            return n > 0;
        }
    }
    return 0;
}

static void build_path(const char *endpoint)
{
    char *p = path;

    p = put(p, endpoint);
    p = put(p, "?aid=582478&real_aid=582478");
    p = put(p, "&device_id=714003710229497&tea_uuid=714003710229497");
    p = put(p, "&web_id=7604137868021548590");
    p = put(p, "&device_platform=web&language=zh&region=CN&sys_region=CN");
    p = put(p, "&pkg_type=release_version&version_code=20800&pc_version=2.1.7");
    p = put(p, "&client_platform=pc_client&runtime=web&runtime_version=3.5.4");
    p = put(p, "&samantha_web=1&use-olympus-account=1&fp=");
    p = put(p, FP_VALUE);
    p = put(p, "&web_tab_id=");
    {
        static const char hex[] = "0123456789abcdef";
        int i;

        for (i = 0; i < 32; i++) {
            *p++ = hex[next_rand() & 15u];
        }
    }
    *p = '\0';
}

/* Append `text` as an escaped JSON string body. */
static char *put_escaped(char *p, const char *text)
{
    while (*text) {
        unsigned char c = (unsigned char)*text;

        if (c == '"' || c == '\\') {
            *p++ = '\\';
            *p++ = (char)c;
        } else if (c == '\n') {
            *p++ = '\\';
            *p++ = 'n';
        } else if (c == '\r') {
            *p++ = '\\';
            *p++ = 'r';
        } else if (c == '\t') {
            *p++ = '\\';
            *p++ = 't';
        } else if (c < 0x20u) {
            /* drop other control characters */
        } else {
            *p++ = (char)c;
        }
        text++;
    }
    return p;
}

static uint32_t build_body(const char *text, const AiSession *sess)
{
    char *p = build;

    p = put(p, "{\"client_meta\":{\"local_conversation_id\":\"local_");
    p = put_hex32(p);
    p = put(p, "\",\"conversation_id\":\"");
    if (sess != 0 && sess->valid) {
        p = put(p, sess->conv);
    }
    p = put(p, "\",\"bot_id\":\"");
    p = put(p, BOT_ID);
    p = put(p, "\",\"last_section_id\":\"");
    if (sess != 0 && sess->valid) {
        p = put(p, sess->sec);
    }
    p = put(p, "\",\"last_message_index\":");
    {
        uint32_t v = (sess != 0 && sess->valid) ? sess->index : 0u;
        char tmp[12];
        int n = 0;

        if (v == 0) {
            tmp[n++] = '0';
        }
        while (v > 0) {
            tmp[n++] = (char)('0' + (int)(v % 10u));
            v /= 10u;
        }
        while (n > 0) {
            *p++ = tmp[--n];
        }
    }
    p = put(p, "},");
    p = put(p, "\"messages\":[{\"local_message_id\":\"");
    {
        static const char hex[] = "0123456789abcdef";
        int i;

        for (i = 0; i < 32; i++) {
            char h = hex[next_rand() & 15u];

            *p++ = h;
            if (i == 7 || i == 11 || i == 15 || i == 19) {
                *p++ = '-';
            }
        }
    }
    p = put(p, "\",\"content_block\":[{\"block_type\":10000,\"content\":{");
    p = put(p, "\"text_block\":{\"text\":\"");
    p = put_escaped(p, text);
    p = put(p, "\",\"icon_url\":\"\",\"icon_url_dark\":\"\",\"summary\":\"\"},");
    p = put(p, "\"pc_event_block\":\"\"},\"block_id\":\"");
    {
        static const char hex[] = "0123456789abcdef";
        int i;

        for (i = 0; i < 32; i++) {
            *p++ = hex[next_rand() & 15u];
        }
    }
    p = put(p, "\",\"parent_id\":\"\",\"meta_info\":[],\"append_fields\":[],");
    p = put(p, "\"is_finish\":true,\"patch_type\":2}],\"message_status\":0}],");
    p = put(p, "\"option\":{\"send_message_scene\":\"\",\"create_time_ms\":0,");
    p = put(p, "\"collect_id\":\"\",\"is_audio\":false,\"answer_with_suggest\":true,");
    p = put(p, "\"tts_switch\":false,\"need_deep_think\":0,");
    p = put(p, "\"click_clear_context\":false,\"from_suggest\":false,");
    p = put(p, "\"is_regen\":false,\"is_replace\":false,\"disable_sse_cache\":false,");
    p = put(p, "\"select_text_action\":\"\",\"resend_for_regen\":false,");
    p = put(p, "\"scene_type\":0,\"unique_key\":\"");
    {
        static const char hex[] = "0123456789abcdef";
        int i;

        for (i = 0; i < 32; i++) {
            char h = hex[next_rand() & 15u];

            *p++ = h;
            if (i == 7 || i == 11 || i == 15 || i == 19) {
                *p++ = '-';
            }
        }
    }
    p = put(p, "\",\"start_seq\":0,\"need_create_conversation\":");
    p = put(p, (sess != 0 && sess->valid) ? "false" : "true");
    p = put(p, ",");
    p = put(p, "\"conversation_init_option\":{\"need_ack_conversation\":true},");
    p = put(p, "\"regen_query_id\":[],\"edit_query_id\":[],\"regen_instruction\":\"\",");
    p = put(p, "\"no_replace_for_regen\":false,\"message_from\":0,");
    p = put(p, "\"shared_app_name\":\"\",\"action_bar_skill_id\":0,");
    p = put(p, "\"sse_recv_event_options\":{\"support_chunk_delta\":true},");
    p = put(p, "\"is_ai_playground\":false},\"chat_ability\":{},");
    p = put(p, "\"ext\":{\"use_deep_think\":\"0\",\"fp\":\"");
    p = put(p, FP_VALUE);
    p = put(p, "\",\"use_submit_pipeline\":\"1\",");
    p = put(p, "\"commerce_credit_config_enable\":\"0\",");
    p = put(p, "\"sub_conv_firstmet_type\":\"1\"}}");
    *p = '\0';
    return (uint32_t)(p - build);
}

/* Emit every `data:` line of an SSE body. */
static uint32_t parse_sse(const uint8_t *buf, uint32_t len)
{
    uint32_t i = 0;
    uint32_t total = 0;

    while (i < len) {
        uint32_t start = i;
        uint32_t end;

        while (i < len && buf[i] != '\n') {
            i++;
        }
        end = i;
        if (i < len) {
            i++;
        }
        if (end > start && buf[end - 1] == '\r') {
            end--;
        }
        if (end - start > 5u && memcmp(buf + start, "data:", 5) == 0) {
            uint32_t p = start + 5u;

            while (p < end && buf[p] == ' ') {
                p++;
            }
            total += emit_event((const char *)buf + p, end - p);
        }
    }
    return total;
}

/* A short pause that still keeps the network stack pumping. */
static void spin_ms(uint32_t ms)
{
    uint32_t t0 = net_millis();

    while (net_millis() - t0 < ms) {
        net_pump_once();
        net_idle();
    }
}

/*
 * The public endpoint drops the odd handshake, so every request re-resolves
 * the name and retries. A fresh lookup usually lands on another edge IP,
 * which is exactly what a stalled TLS handshake needs.
 */
static int open_retry(HttpConn *conn, HttpStream *stream,
                      char *err, uint32_t err_cap)
{
    int attempt;

    for (attempt = 0; attempt < 3; attempt++) {
        uint32_t ip = 0;

        if (dns_resolve(DOUBAO_HOST, &ip) != 0) {
            spin_ms(600);
            continue;
        }
        if (attempt > 0) {
            char ip_text[20];

            net_ip_to_str(ip, ip_text);
            vga_write(tr("ai: retry via ", "ai：换 IP 重试 "));
            vga_writeln(ip_text);
        }
        err[0] = '\0';
        if (http_open(conn, DOUBAO_HOST, ip, DOUBAO_PORT, 1, 0, stream,
                      err, err_cap) == 0) {
            return 0;
        }
        spin_ms(700);
    }
    return -1;
}

int doubao_chat(const char *text)
{
    char cfg[512];
    char sid[384];
    char err[96];
    uint32_t cfg_len = 0;
    uint32_t body_len;
    uint32_t ip = 0;
    uint32_t got = 0;
    uint32_t shown;
    AiSession sess_state;
    AiSession *sess = &sess_state;
    HttpConn conn;
    HttpStream stream;
    int status;

    if (text == 0 || text[0] == '\0') {
        return -1;
    }

    if (cfg_read(cfg, sizeof(cfg), &cfg_len) != 0 ||
        extract_session(cfg, cfg_len, sid, sizeof(sid)) != 0) {
        vga_writeln(tr("ai: no sessionid yet. Run: ai key <sessionid>",
                       "ai：还没有 sessionid。请先运行：ai key <你的sessionid>"));
        return -1;
    }

    sess_load(sess);
    if (sess->valid && sess->turns >= MAX_TURNS) {
        vga_write(tr("ai: context full (", "ai：上下文已满（"));
        {
            char num[8];
            int n = 0;
            char tmp[8];
            int t = 0;
            uint32_t v = MAX_TURNS;

            while (v > 0) {
                tmp[t++] = (char)('0' + (int)(v % 10u));
                v /= 10u;
            }
            while (t > 0) {
                num[n++] = tmp[--t];
            }
            num[n] = '\0';
            vga_write(num);
        }
        vga_writeln(tr(" turns). Run `ai end` to close it and start fresh.",
                       " 轮）。先运行 ai end 结束它，再开新的。"));
        return -1;
    }

    if (!nic_present()) {
        vga_writeln(tr("ai: no network card.", "ai：没有检测到网卡。"));
        return -1;
    }
    if (!net_have_ip()) {
        vga_writeln(tr("ai: no IP yet, running DHCP...",
                       "ai：还没有 IP，正在运行 DHCP……"));
        if (net_dhcp() != 0) {
            vga_writeln(tr("ai: DHCP failed.", "ai：DHCP 失败。"));
            return -1;
        }
    }
    if (dns_resolve(DOUBAO_HOST, &ip) != 0) {
        vga_writeln(tr("ai: cannot resolve www.doubao.com",
                       "ai：无法解析 www.doubao.com"));
        return -1;
    }
    {
        char ip_text[20];

        net_ip_to_str(ip, ip_text);
        vga_write(tr("ai: server ip ", "ai：服务器 IP "));
        vga_writeln(ip_text);
    }

    build_path("/chat/completion");
    body_len = build_body(text, sess);

    {
        char *p = headers;

        p = put(p, "Accept: text/event-stream\r\n");
        p = put(p, "Content-Type: application/json\r\n");
        p = put(p, "Cookie: sessionid=");
        p = put(p, sid);
        p = put(p, "\r\n");
        *p = '\0';
    }

    vga_writeln(tr("ai: connecting to www.doubao.com ...",
                   "ai：正在连接 www.doubao.com……"));
    err[0] = '\0';
    if (open_retry(&conn, &stream, err, sizeof(err)) != 0) {
        vga_write(tr("ai: TLS failed after retries: ",
                     "ai：重试后仍握手失败："));
        vga_writeln(err[0] ? err : tr("unknown", "未知错误"));
        return -1;
    }

    vga_writeln(tr("ai: thinking ...", "ai：正在思考……"));
    status = http_request(&stream, "POST", DOUBAO_HOST, path, headers,
                          (const uint8_t *)build, body_len,
                          reply, sizeof(reply), &got, 0, 0);
    http_close(&conn);

    if (status < 200 || status >= 300) {
        vga_write(tr("ai: HTTP status ", "ai：HTTP 状态码 "));
        {
            char num[12];
            int n = 0;
            uint32_t v = (uint32_t)(status < 0 ? 0 : status);
            char tmp[12];
            int t = 0;

            if (v == 0) {
                tmp[t++] = '0';
            }
            while (v > 0) {
                tmp[t++] = (char)('0' + (int)(v % 10u));
                v /= 10u;
            }
            while (t > 0) {
                num[n++] = tmp[--t];
            }
            num[n] = '\0';
            vga_writeln(num);
        }
        if (got > 0) {
            uint32_t cap = got < 300u ? got : 300u;
            uint32_t k;

            for (k = 0; k < cap; k++) {
                char c = (char)reply[k];

                vga_putc(c >= 0x20 && c < 0x7F ? c : ' ');
            }
            vga_putc('\n');
        }
        if (status < 0) {
            vga_writeln(tr("ai: connection dropped.",
                           "ai：连接中断。"));
        }
        return -1;
    }

    if (got > 0 && body_is_json(reply, got)) {
        uint32_t code = find_key_num((const char *)reply, got, "\"code\":");

        if (code == 710012001u) {
            vga_writeln(tr("ai: login invalid - the sessionid is wrong or expired.",
                           "ai：登录失效——sessionid 不对或已过期。"));
            vga_writeln(tr("ai: grab a fresh one from the browser and run ai key again.",
                           "ai：请从浏览器重新取一个，再运行 ai key。"));
        } else if (code == 710022004u) {
            vga_writeln(tr("ai: Doubao wants a human check. Open doubao.com in a",
                           "ai：豆包要求人机验证。请在浏览器打开 doubao.com，"));
            vga_writeln(tr("ai: browser, slide the captcha, then try again.",
                           "ai：过一下滑块验证，然后再试。"));
        } else if (code == 710022002u) {
            vga_writeln(tr("ai: request blocked by risk control (msToken).",
                           "ai：请求被风控拦下（msToken）。"));
            vga_writeln(tr("ai: wait a few minutes or switch networks.",
                           "ai：等几分钟，或者换个网络。"));
        } else {
            vga_write(tr("ai: server said: ", "ai：服务器说："));
            print_key_string((const char *)reply, got, "\"message\":");
            vga_putc('\n');
            if (code != 0) {
                vga_write(tr("ai: code ", "ai：错误码 "));
                {
                    char num[12];
                    int n = 0;
                    char tmp[12];
                    int t = 0;
                    uint32_t v = code;

                    while (v > 0) {
                        tmp[t++] = (char)('0' + (int)(v % 10u));
                        v /= 10u;
                    }
                    while (t > 0) {
                        num[n++] = tmp[--t];
                    }
                    num[n] = '\0';
                    vga_writeln(num);
                }
            }
        }
        return -1;
    }

    g_user_text = text;
    g_echo_checked = 0;
    vga_writeln(tr("----- Doubao -----", "----- 豆包 -----"));
    shown = parse_sse(reply, got);
    vga_putc('\n');
    vga_writeln(tr("------------------", "------------------"));

    /* Remember where this conversation lives so the next turn continues it. */
    if (!sess->valid) {
        if (grab_id((const char *)reply, got, "\"conversation_id\":",
                    sess->conv, sizeof(sess->conv))) {
            sess->valid = 1;
            grab_id((const char *)reply, got, "\"section_id\":",
                    sess->sec, sizeof(sess->sec));
        }
    } else {
        char fresh[20];

        if (grab_id((const char *)reply, got, "\"section_id\":",
                    fresh, sizeof(fresh))) {
            strcpy(sess->sec, fresh);
        }
    }
    if (sess->valid) {
        sess->index += 2u;
        sess->turns += 1u;
        sess_save(sess);
    }

    if (sess->valid) {
        char num[12];
        int n = 0;
        char tmp[12];
        int t = 0;
        uint32_t v;

        vga_write(tr("[turn ", "[第 "));
        v = sess->turns;
        if (v == 0) {
            tmp[t++] = '0';
        }
        while (v > 0) {
            tmp[t++] = (char)('0' + (int)(v % 10u));
            v /= 10u;
        }
        while (t > 0) {
            num[n++] = tmp[--t];
        }
        num[n] = '\0';
        vga_write(num);
        vga_writeln(tr("/20, context kept]", "/20 轮，上下文保留]"));
    }

    if (shown == 0) {
        uint32_t k;

        vga_write(tr("ai: empty answer, raw bytes: ", "ai：回复为空，原始字节："));
        {
            char num[12];
            int n = 0;
            char tmp[12];
            int t = 0;
            uint32_t v = got;

            if (v == 0) {
                tmp[t++] = '0';
            }
            while (v > 0) {
                tmp[t++] = (char)('0' + (int)(v % 10u));
                v /= 10u;
            }
            while (t > 0) {
                num[n++] = tmp[--t];
            }
            num[n] = '\0';
            vga_writeln(num);
        }
        for (k = 0; k < got && k < 400u; k++) {
            unsigned char c = reply[k];

            if (c == '\n') {
                vga_putc('|');
            } else if (c >= 0x20 && c < 0x7F) {
                vga_putc((char)c);
            } else {
                vga_putc('.');
            }
        }
        vga_putc('\n');
        return -1;
    }
    return 0;
}

/*
 * Offline check of the reply path: feed a canned SSE stream through the
 * exact parser the live call uses, so the event decoding, the JSON escape
 * handling and the 16x16 Chinese rendering are all exercised without a
 * network or a valid sessionid.
 */
int doubao_selftest(void)
{
    static const char sample[] =
        "data: {\"text\":\"\\u4f60\\u597d\\uff0c\\u6211\\u662f\\u8c46\\u5305\\u3002\"}\n\n"
        "data: {\"text\":\"\\u8fd9\\u662f\\u4e00\\u6761\\u79bb\\u7ebf\\u6d4b\\u8bd5\\u3002\"}\n\n"
        "data: {\"text\":\"plain ascii ok, quote \\\" and tab \\t done\"}\n\n";
    uint32_t shown;

    vga_writeln(tr("ai selftest: parsing a canned reply stream",
                   "ai 自检：解析一段内置的回复数据流"));
    vga_writeln(tr("----- Doubao -----", "----- 豆包 -----"));
    shown = parse_sse((const uint8_t *)sample, (uint32_t)strlen(sample));
    vga_putc('\n');
    vga_writeln(tr("------------------", "------------------"));

    if (shown == 0) {
        vga_writeln(tr("ai selftest: FAILED, parser produced nothing.",
                       "ai 自检：失败，解析器没有输出。"));
        return -1;
    }
    vga_writeln(tr("ai selftest: parser and CJK display OK.",
                   "ai 自检：解析器和中文显示正常。"));
    return 0;
}

/* Report the current conversation without touching the network. */
int doubao_ctx(void)
{
    AiSession sess;

    if (sess_load(&sess) != 0) {
        vga_writeln(tr("ai: no active context (next message starts a new one).",
                       "ai：当前没有上下文（下一句话会新开一个会话）。"));
        return 0;
    }
    vga_write(tr("ai: conversation ", "ai：当前会话 "));
    vga_writeln(sess.conv);
    vga_write(tr("ai: turns used    ", "ai：已用轮数   "));
    {
        char tmp[8];
        int t = 0;
        uint32_t v = sess.turns;

        if (v == 0) {
            tmp[t++] = '0';
        }
        while (v > 0) {
            tmp[t++] = (char)('0' + (int)(v % 10u));
            v /= 10u;
        }
        while (t > 0) {
            vga_putc(tmp[--t]);
        }
    }
    vga_writeln(tr(" / 20", " / 20"));
    vga_writeln(tr("ai: `ai end` deletes it from your Doubao account.",
                   "ai：`ai end` 会把它从你的豆包账号里删掉。"));
    return 0;
}

/*
 * Close the context: remove the conversation from the Doubao account (so the
 * sidebar does not fill up with MiniOS threads) and forget it locally.
 */
int doubao_end(int force)
{
    AiSession sess;
    char cfg[512];
    char sid[384];
    char err[96];
    uint32_t cfg_len = 0;
    uint32_t ip = 0;
    uint32_t got = 0;
    uint32_t blen;
    HttpConn conn;
    HttpStream stream;
    int status;
    char *p;
    int code_ok;
    int had = 0;

    if (force) {
        sess_drop();
        vga_writeln(tr("ai: local context dropped, the server copy is untouched.",
                       "ai：本地上下文已清除，服务端那条没动。"));
        return 0;
    }
    if (sess_load(&sess) != 0) {
        vga_writeln(tr("ai: nothing to close, no context stored.",
                       "ai：没有可结束的上下文。"));
        return 0;
    }
    had = 1;

    if (cfg_read(cfg, sizeof(cfg), &cfg_len) != 0 ||
        extract_session(cfg, cfg_len, sid, sizeof(sid)) != 0) {
        vga_writeln(tr("ai: no sessionid, cannot delete on the server.",
                       "ai：没有 sessionid，无法在服务端删除。"));
        vga_writeln(tr("ai: local context cleared anyway.",
                       "ai：本地上下文已经清掉。"));
        sess_drop();
        return had;
    }
    if (!nic_present()) {
        vga_writeln(tr("ai: no network card, cleared locally only.",
                       "ai：没有网卡，只清了本地。"));
        sess_drop();
        return 0;
    }
    if (!net_have_ip() && net_dhcp() != 0) {
        vga_writeln(tr("ai: DHCP failed, cleared locally only.",
                       "ai：DHCP 失败，只清了本地。"));
        sess_drop();
        return 0;
    }
    if (dns_resolve(DOUBAO_HOST, &ip) != 0) {
        vga_writeln(tr("ai: DNS failed, cleared locally only.",
                       "ai：域名解析失败，只清了本地。"));
        sess_drop();
        return 0;
    }

    build_path("/samantha/thread/delete");
    p = build;
    p = put(p, "{\"thread_id\":\"");
    p = put(p, sess.conv);
    p = put(p, "\"}");
    blen = (uint32_t)(p - build);

    {
        char *h = headers;

        h = put(h, "Content-Type: application/json\r\n");
        h = put(h, "Cookie: sessionid=");
        h = put(h, sid);
        h = put(h, "\r\n");
        *h = '\0';
    }

    vga_writeln(tr("ai: deleting the conversation from your account ...",
                   "ai：正在从你的账号里删除这条会话……"));
    err[0] = '\0';
    if (open_retry(&conn, &stream, err, sizeof(err)) != 0) {
        vga_writeln(tr("ai: cannot reach the server, nothing was deleted.",
                       "ai：连不上服务器，这次没有删除。"));
        vga_writeln(tr("ai: the conversation is still recorded, run `ai end` later,",
                       "ai：会话还记着，稍后再运行一次 `ai end`，"));
        vga_writeln(tr("ai: or `ai end force` to forget it locally only.",
                       "ai：或用 `ai end force` 只清本地。"));
        return -1;
    }
    status = http_request(&stream, "POST", DOUBAO_HOST, path, headers,
                          (const uint8_t *)build, blen,
                          reply, sizeof(reply), &got, 0, 0);
    http_close(&conn);

    code_ok = 0;
    if (status >= 200 && status < 300 && got > 0) {
        /* {"code":0,...} means the thread is gone. */
        if (find_key_num((const char *)reply, got, "\"code\":") == 0) {
            code_ok = 1;
        }
    }

    if (code_ok) {
        sess_drop();
        vga_writeln(tr("ai: deleted, context closed. Next message starts fresh.",
                       "ai：已删除，上下文结束。下一句会新开会话。"));
        return 0;
    }
    vga_writeln(tr("ai: server did not confirm the delete, so it stays recorded.",
                   "ai：服务端没确认删除，会话记录还留着。"));
    vga_writeln(tr("ai: try `ai end` again, or `ai end force` to forget it locally.",
                   "ai：再试一次 `ai end`，或用 `ai end force` 只清本地。"));
    return -1;
}
