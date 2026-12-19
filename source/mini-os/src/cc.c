#include "cc.h"
#include "vga.h"
#include "serial.h"
#include "string.h"
#include "fat12.h"

#ifdef CC_HOST_TEST
#include <stdio.h>
#define CC_NEWLINE "\n"
#else
#define CC_NEWLINE "\r\n"
#endif

/*
 * MiniOS C interpreter.
 *
 * Supported subset:
 *   int  variables (global and local), =, ?:, ||, &&, |, ^, &, ==, !=,
 *        <, <=, >, >=, <<, >>, +, -, *, /, %, unary - ! ~, ++, --
 *   if/else, while, for, break, continue, return, blocks, comments
 *   functions with up to 6 int parameters, recursion
 *   printf("%d %s %c %x %5d ..."), putchar, puts
 *
 * Deliberately missing: pointers, arrays, structs, chars/floats, macros.
 * Everything is a 32 bit int.  One preprocessor feature exists: #include
 * "LIB.H" pulls another source file in from the current FAT12 directory, so a
 * program can be split into a library plus a main file.  See cc_run_pp().
 */

#define CC_MAX_NODES 12288
#define CC_MAX_FUNCS 96
#define CC_MAX_VARS 96
#define CC_MAX_GLOBALS 192
#define CC_MAX_PARAMS 32
#define CC_MAX_DEPTH 48
#define CC_MAX_STRINGS 768
#define CC_MAX_ELEMS 65536     /* array cells across all active frames */
#define CC_STR_LEN 256
#define CC_NAME_LEN 32

/* ---- output ----------------------------------------------------------- */

/* When non-null, all formatted output is captured here (sprintf). */
static char *cc_out_buf;
static int cc_out_pos;
static int cc_out_cap;

static void cc_char(char c)
{
    if (cc_out_buf != 0) {
        if (cc_out_pos < cc_out_cap - 1) {
            cc_out_buf[cc_out_pos++] = c;
        }
        return;
    }
#ifdef CC_HOST_TEST
    putchar(c);
#else
    vga_putc(c);
#endif
}

static void cc_text(const char *s)
{
    while (*s) {
        cc_char(*s++);
    }
}

static void cc_line(const char *s)
{
    cc_text(s);
    cc_char('\n');
}

/* ---- tokens ----------------------------------------------------------- */

enum {
    TK_EOF,
    TK_NUM,
    TK_ID,
    TK_STR,
    TK_PUNCT,
    TK_KEY
};

typedef struct {
    int type;
    int32_t num;
    int64_t lval;     /* full integer literal (also used for 64-bit) */
    double dval;      /* value of a floating point literal */
    int is_float;     /* 1 when the literal had a decimal point/exponent */
    int is_unsigned;  /* 1 when the literal had a u/U suffix */
    int is_long;      /* 1 when the literal had a ll/LL suffix */
    int int_kind;     /* 0=int 1=uint 2=llong 3=ullong */
    int flt_kind;     /* 0=double 1=float 2=long double */
    int num_base;     /* 10, 16, 8, 2 */
    int str_kind;     /* 0=char,1=char8_t,2=char16_t,3=char32_t,4=wchar_t */
    int char_kind;    /* same encoding for character constants */
    char text[CC_NAME_LEN];
    int str_index;
    int line;
} Token;

typedef struct {
    const char *src;
    uint32_t len;
    uint32_t pos;
    int line;
    Token current;
} Lexer;

static Lexer lex;
static char strings[CC_MAX_STRINGS][CC_STR_LEN];
static unsigned char string_kinds[CC_MAX_STRINGS];
static int nstrings;
static int cc_err;
static char cc_errmsg[96];
static int cc_errline;

static void cc_fail(const char *msg)
{
    if (!cc_err) {
        cc_err = 1;
        strncpy(cc_errmsg, msg, sizeof(cc_errmsg) - 1);
        cc_errline = lex.current.line > 0 ? lex.current.line : lex.line;
    }
}

/* Intern a short label name in the string table so AST nodes can refer to
   it by a small index (also serialized in MOSCCBIN). */
static int cc_intern_string(const char *s)
{
    int i;

    for (i = 0; i < nstrings; i++) {
        if (strcmp(strings[i], s) == 0) {
            return i;
        }
    }
    if (nstrings >= CC_MAX_STRINGS) {
        cc_fail("too many string literals/labels");
        return 0;
    }
    strncpy(strings[nstrings], s, CC_STR_LEN - 1);
    strings[nstrings][CC_STR_LEN - 1] = 0;
    return nstrings++;
}

static int is_digit(int c)
{
    return c >= '0' && c <= '9';
}

static int is_alpha(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int is_alnum(int c)
{
    return is_alpha(c) || is_digit(c);
}

static int lex_peek(Lexer *l, uint32_t ahead)
{
    uint32_t p = l->pos + ahead;

    return p < l->len ? (unsigned char)l->src[p] : 0;
}

/* Decode one backslash escape; l->pos points just after the backslash. */
static int lex_escape(Lexer *l)
{
    int c = (l->pos < l->len) ? (unsigned char)l->src[l->pos++] : 0;
    int v;
    int count;

    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case 'a': return 7;
    case 'b': return 8;
    case 'f': return 12;
    case 'v': return 11;
    case 'e': return 27;
    case '\\': return '\\';
    case '\'': return '\'';
    case '"': return '"';
    case '?': return '?';
    default: break;
    }
    if (c >= '0' && c <= '7') {
        v = c - '0';
        count = 1;
        while (count < 3 && l->pos < l->len &&
               l->src[l->pos] >= '0' && l->src[l->pos] <= '7') {
            v = v * 8 + (l->src[l->pos++] - '0');
            count++;
        }
        return v & 0xff;
    }
    if (c == 'x' || c == 'X') {
        v = 0;
        count = 0;
        while (l->pos < l->len) {
            int d = (unsigned char)l->src[l->pos];
            int hv;

            if (d >= '0' && d <= '9') hv = d - '0';
            else if (d >= 'a' && d <= 'f') hv = d - 'a' + 10;
            else if (d >= 'A' && d <= 'F') hv = d - 'A' + 10;
            else break;
            v = v * 16 + hv;
            count++;
            l->pos++;
        }
        if (count == 0) {
            return 'x';
        }
        return v & 0xff;
    }
    if (c == 'u' || c == 'U') {
        int want = (c == 'u') ? 4 : 8;
        int got = 0;
        uint32_t cp = 0;
        while (got < want && l->pos < l->len) {
            int d = (unsigned char)l->src[l->pos];
            int hv;
            if (d >= '0' && d <= '9') hv = d - '0';
            else if (d >= 'a' && d <= 'f') hv = d - 'a' + 10;
            else if (d >= 'A' && d <= 'F') hv = d - 'A' + 10;
            else break;
            cp = cp * 16u + (uint32_t)hv;
            l->pos++;
            got++;
        }
        return (int)cp;
    }
    return c;
}

static void lex_next(Lexer *l)
{
    Token *t = &l->current;
    int c;

    for (;;) {
        c = lex_peek(l, 0);
        if (c == '\n') {
            l->line++;
            l->pos++;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') {
            l->pos++;
            continue;
        }
        if (c == '\\' && (lex_peek(l, 1) == '\n' ||
                            (lex_peek(l, 1) == '\r' && lex_peek(l, 2) == '\n'))) {
            l->pos += (lex_peek(l, 1) == '\r') ? 3 : 2;
            l->line++;
            continue;
        }
        if (c == '/' && lex_peek(l, 1) == '/') {
            while (l->pos < l->len && l->src[l->pos] != '\n') {
                l->pos++;
            }
            continue;
        }
        if (c == '/' && lex_peek(l, 1) == '*') {
            l->pos += 2;
            while (l->pos + 1 < l->len &&
                   !(l->src[l->pos] == '*' && l->src[l->pos + 1] == '/')) {
                if (l->src[l->pos] == '\n') {
                    l->line++;
                }
                l->pos++;
            }
            l->pos += 2;
            continue;
        }
        break;
    }

    t->line = l->line;
    t->str_index = -1;

    if (c == 0 && l->pos >= l->len) {
        t->type = TK_EOF;
        t->text[0] = 0;
        return;
    }

    {
        int pk = 0;
        uint32_t skip = 0;
        if (c == 'u' && lex_peek(l, 1) == '8' &&
            (lex_peek(l, 2) == '"' || lex_peek(l, 2) == '\'')) {
            pk = 1; skip = 2;
        } else if (c == 'u' && (lex_peek(l, 1) == '"' || lex_peek(l, 1) == '\'')) {
            pk = 2; skip = 1;
        } else if (c == 'U' && (lex_peek(l, 1) == '"' || lex_peek(l, 1) == '\'')) {
            pk = 3; skip = 1;
        } else if (c == 'L' && (lex_peek(l, 1) == '"' || lex_peek(l, 1) == '\'')) {
            pk = 4; skip = 1;
        }
        if (skip > 0) {
            l->pos += skip;
            t->str_kind = pk;
            t->char_kind = pk;
            c = lex_peek(l, 0);
            if (c == '"') {
                /* handled by the string literal branch below */
            } else if (c == '\'') {
                /* handled by the character constant branch below */
            }
        } else {
            t->str_kind = 0;
            t->char_kind = 0;
        }
    }

    if (is_digit(c) || (c == '.' && is_digit(lex_peek(l, 1)))) {
        uint64_t value = 0;
        int is_float = 0;
        int is_uns = 0;
        int lcount = 0;
        int base = 10;
        int flt_kind = 0;
        double dval = 0.0;

        if (c == '.') {
            /* .5 style decimal floating constant */
            double scale = 0.1;
            is_float = 1;
            l->pos++;
            while (l->pos < l->len) {
                int d = (unsigned char)l->src[l->pos];
                if (d == '\'') { l->pos++; continue; }
                if (!is_digit(d)) break;
                dval += (double)(d - '0') * scale;
                scale *= 0.1;
                l->pos++;
            }
        } else if (c == '0' && (lex_peek(l, 1) == 'x' || lex_peek(l, 1) == 'X')) {
            int frac_digits = 0;
            double frac_scale = 1.0 / 16.0;
            base = 16;
            l->pos += 2;
            while (l->pos < l->len) {
                int d = (unsigned char)l->src[l->pos];
                int v;
                if (d == '\'') { l->pos++; continue; }
                if (d >= '0' && d <= '9') v = d - '0';
                else if (d >= 'a' && d <= 'f') v = d - 'a' + 10;
                else if (d >= 'A' && d <= 'F') v = d - 'A' + 10;
                else break;
                value = value * 16u + (uint64_t)v;
                l->pos++;
            }
            if (lex_peek(l, 0) == '.') {
                is_float = 1;
                dval = (double)value;
                l->pos++;
                while (l->pos < l->len) {
                    int d = (unsigned char)l->src[l->pos];
                    int v;
                    if (d == '\'') { l->pos++; continue; }
                    if (d >= '0' && d <= '9') v = d - '0';
                    else if (d >= 'a' && d <= 'f') v = d - 'a' + 10;
                    else if (d >= 'A' && d <= 'F') v = d - 'A' + 10;
                    else break;
                    dval += (double)v * frac_scale;
                    frac_scale /= 16.0;
                    frac_digits++;
                    l->pos++;
                }
            }
            if (lex_peek(l, 0) == 'p' || lex_peek(l, 0) == 'P') {
                int esign = 1;
                int exp2 = 0;
                int digits = 0;
                int k;
                if (!is_float) {
                    is_float = 1;
                    dval = (double)value;
                }
                l->pos++;
                if (lex_peek(l, 0) == '+' || lex_peek(l, 0) == '-') {
                    if (lex_peek(l, 0) == '-') esign = -1;
                    l->pos++;
                }
                while (l->pos < l->len) {
                    int d = (unsigned char)l->src[l->pos];
                    if (d == '\'') { l->pos++; continue; }
                    if (!is_digit(d)) break;
                    if (exp2 < 100000) exp2 = exp2 * 10 + (d - '0');
                    l->pos++;
                    digits++;
                }
                if (digits == 0) {
                    exp2 = 0;
                } else {
                    for (k = 0; k < exp2 && k < 1200; k++) {
                        if (esign > 0) dval *= 2.0;
                        else dval /= 2.0;
                    }
                }
            }
            (void)frac_digits;
        } else if (c == '0' && (lex_peek(l, 1) == 'b' || lex_peek(l, 1) == 'B')) {
            base = 2;
            l->pos += 2;
            while (l->pos < l->len) {
                int d = (unsigned char)l->src[l->pos];
                if (d == '\'') { l->pos++; continue; }
                if (d != '0' && d != '1') break;
                value = value * 2u + (uint64_t)(d - '0');
                l->pos++;
            }
        } else if (c == '0' && ((lex_peek(l, 1) >= '0' &&
                   lex_peek(l, 1) <= '7') || lex_peek(l, 1) == '\'')) {
            base = 8;
            l->pos++;
            while (l->pos < l->len) {
                int d = (unsigned char)l->src[l->pos];
                if (d == '\'') { l->pos++; continue; }
                if (d < '0' || d > '7') break;
                value = value * 8u + (uint64_t)(d - '0');
                l->pos++;
            }
        } else {
            base = 10;
            while (l->pos < l->len) {
                int d = (unsigned char)l->src[l->pos];
                if (d == '\'') { l->pos++; continue; }
                if (!is_digit(d)) break;
                value = value * 10u + (uint64_t)(d - '0');
                l->pos++;
            }
            if (lex_peek(l, 0) == '.') {
                double scale = 0.1;
                is_float = 1;
                dval = (double)value;
                l->pos++;
                while (l->pos < l->len) {
                    int d = (unsigned char)l->src[l->pos];
                    if (d == '\'') { l->pos++; continue; }
                    if (!is_digit(d)) break;
                    dval += (double)(d - '0') * scale;
                    scale *= 0.1;
                    l->pos++;
                }
            }
        }
        if (base == 10 &&
            (lex_peek(l, 0) == 'e' || lex_peek(l, 0) == 'E')) {
            int save = (int)l->pos;
            int esign = 1;
            int exp10 = 0;
            int digits = 0;
            l->pos++;
            if (lex_peek(l, 0) == '+' || lex_peek(l, 0) == '-') {
                if (lex_peek(l, 0) == '-') esign = -1;
                l->pos++;
            }
            while (l->pos < l->len) {
                int d = (unsigned char)l->src[l->pos];
                if (d == '\'') { l->pos++; continue; }
                if (!is_digit(d)) break;
                if (exp10 < 100000) exp10 = exp10 * 10 + (d - '0');
                l->pos++;
                digits++;
            }
            if (digits == 0) {
                l->pos = (uint32_t)save;
            } else {
                int k;
                if (!is_float) {
                    is_float = 1;
                    dval = (double)value;
                }
                for (k = 0; k < exp10 && k < 1200; k++) {
                    if (esign > 0) dval *= 10.0;
                    else dval *= 0.1;
                }
            }
        }
        if (is_float) {
            if (lex_peek(l, 0) == 'f' || lex_peek(l, 0) == 'F') {
                l->pos++;
                /* C23 extended suffixes f16/f32/f64/f128 */
                if (is_digit(lex_peek(l, 0))) {
                    while (is_digit(lex_peek(l, 0))) l->pos++;
                }
                flt_kind = 1;
            } else if (lex_peek(l, 0) == 'l' || lex_peek(l, 0) == 'L') {
                l->pos++;
                flt_kind = 2;
            }
        } else {
            for (;;) {
                int u = lex_peek(l, 0);
                if (u == 'u' || u == 'U') { is_uns = 1; l->pos++; continue; }
                if (u == 'l' || u == 'L') { lcount++; l->pos++; continue; }
                if ((u == 'w' || u == 'W') &&
                    (lex_peek(l, 1) == 'b' || lex_peek(l, 1) == 'B')) {
                    l->pos += 2;    /* C23 wb bit-precise literal suffix */
                    continue;
                }
                break;
            }
        }
        t->type = TK_NUM;
        t->is_float = is_float;
        t->is_unsigned = is_uns;
        t->is_long = (lcount >= 2);
        t->flt_kind = flt_kind;
        t->num_base = base;
        t->num = (int32_t)value;
        t->dval = is_float ? dval : (double)value;
        {
            int ik;
            if (is_float) {
                ik = 0;
            } else if (is_uns) {
                ik = (value <= 0xFFFFFFFFULL) ? 1 : 3;
                if (lcount >= 2 && value > 0xFFFFFFFFULL) ik = 3;
            } else if (base == 10) {
                if (value <= 0x7FFFFFFFULL) ik = 0;
                else if (value <= 0x7FFFFFFFFFFFFFFFULL) ik = 2;
                else ik = 3;
            } else {
                if (value <= 0x7FFFFFFFULL) ik = 0;
                else if (value <= 0xFFFFFFFFULL) ik = 1;
                else if (value <= 0x7FFFFFFFFFFFFFFFULL) ik = 2;
                else ik = 3;
            }
            if (lcount >= 1 && !is_uns && base == 10 && value > 0x7FFFFFFFULL) {
                ik = 2;
            }
            t->int_kind = ik;
            if (ik == 2 || ik == 3) t->is_long = 1;
        }
        t->lval = (int64_t)value;
        return;
    }

    if (is_alpha(c)) {
        int n = 0;

        while (l->pos < l->len && is_alnum((unsigned char)l->src[l->pos])) {
            if (n < CC_NAME_LEN - 1) {
                t->text[n++] = l->src[l->pos];
            }
            l->pos++;
        }
        t->text[n] = 0;
        if (strcmp(t->text, "int") == 0 || strcmp(t->text, "void") == 0 ||
            strcmp(t->text, "double") == 0 ||
            strcmp(t->text, "if") == 0 || strcmp(t->text, "else") == 0 ||
            strcmp(t->text, "while") == 0 || strcmp(t->text, "for") == 0 ||
            strcmp(t->text, "return") == 0 || strcmp(t->text, "break") == 0 ||
            strcmp(t->text, "continue") == 0 ||
            strcmp(t->text, "char") == 0 ||
            strcmp(t->text, "struct") == 0 ||
            strcmp(t->text, "union") == 0 ||
            strcmp(t->text, "enum") == 0 ||
            strcmp(t->text, "short") == 0 ||
            strcmp(t->text, "long") == 0 ||
            strcmp(t->text, "float") == 0 ||
            strcmp(t->text, "sizeof") == 0 ||
            strcmp(t->text, "typedef") == 0 ||
            strcmp(t->text, "unsigned") == 0 ||
            strcmp(t->text, "signed") == 0 ||
            strcmp(t->text, "static") == 0 ||
            strcmp(t->text, "const") == 0 ||
            strcmp(t->text, "volatile") == 0 ||
            strcmp(t->text, "restrict") == 0 ||
            strcmp(t->text, "extern") == 0 ||
            strcmp(t->text, "auto") == 0 ||
            strcmp(t->text, "register") == 0 ||
            strcmp(t->text, "inline") == 0 ||
            strcmp(t->text, "_Bool") == 0 ||
            strcmp(t->text, "do") == 0 ||
            strcmp(t->text, "switch") == 0 ||
            strcmp(t->text, "case") == 0 ||
            strcmp(t->text, "default") == 0 ||
            strcmp(t->text, "goto") == 0 ||
            strcmp(t->text, "bool") == 0 ||
            strcmp(t->text, "true") == 0 ||
            strcmp(t->text, "false") == 0 ||
            strcmp(t->text, "nullptr") == 0 ||
            strcmp(t->text, "_Generic") == 0 ||
            strcmp(t->text, "_Static_assert") == 0 ||
            strcmp(t->text, "static_assert") == 0 ||
            strcmp(t->text, "typeof") == 0 ||
            strcmp(t->text, "typeof_unqual") == 0 ||
            strcmp(t->text, "alignof") == 0 ||
            strcmp(t->text, "_Alignof") == 0 ||
            strcmp(t->text, "alignas") == 0 ||
            strcmp(t->text, "_Alignas") == 0 ||
            strcmp(t->text, "constexpr") == 0 ||
            strcmp(t->text, "_Noreturn") == 0 ||
            strcmp(t->text, "thread_local") == 0 ||
            strcmp(t->text, "_Thread_local") == 0 ||
            strcmp(t->text, "_BitInt") == 0 ||
            strcmp(t->text, "_Atomic") == 0 ||
            strcmp(t->text, "_Complex") == 0 ||
            strcmp(t->text, "_Imaginary") == 0 ||
            strcmp(t->text, "_Decimal32") == 0 ||
            strcmp(t->text, "_Decimal64") == 0 ||
            strcmp(t->text, "_Decimal128") == 0 ||
            strcmp(t->text, "_Float16") == 0 ||
            strcmp(t->text, "_Float32") == 0 ||
            strcmp(t->text, "_Float64") == 0 ||
            strcmp(t->text, "_Float128") == 0 ||
            strcmp(t->text, "__fp16") == 0 ||
            strcmp(t->text, "__float128") == 0) {
            t->type = TK_KEY;
        } else {
            t->type = TK_ID;
        }
        return;
    }

    if (c == '"') {
        int n = 0;

        if (nstrings >= CC_MAX_STRINGS) {
            /* Never silently overwrite an earlier literal: consume the whole
             * token to keep the lexer in sync, then report the limit. */
            cc_fail("too many string literals");
            l->pos++;
            while (l->pos < l->len && l->src[l->pos] != '"') {
                if (l->src[l->pos] == '\\' && l->pos + 1 < l->len) {
                    l->pos++;
                }
                l->pos++;
            }
            if (l->pos < l->len) {
                l->pos++;
            }
            t->type = TK_STR;
            t->str_index = 0;
            return;
        }
        l->pos++;
        for (;;) {
            while (l->pos < l->len && l->src[l->pos] != '"') {
                int ch;

                if (l->src[l->pos] == '\n') {
                    l->line++;
                }
                if (l->src[l->pos] == '\\') {
                    l->pos++;
                    ch = lex_escape(l);
                } else {
                    ch = (unsigned char)l->src[l->pos++];
                }
                if (t->str_kind == 0 || t->str_kind == 1) {
                    if (ch >= 0x80) {
                        /* encode UCN/non-ASCII as UTF-8 for narrow strings */
                        unsigned cp = (unsigned)ch & 0xFFFFFFFFu;
                        if (cp < 0x800u) {
                            if (n < CC_STR_LEN - 2) {
                                strings[nstrings][n++] = (char)(0xC0 | (cp >> 6));
                                strings[nstrings][n++] = (char)(0x80 | (cp & 0x3F));
                            }
                        } else if (cp < 0x10000u) {
                            if (n < CC_STR_LEN - 3) {
                                strings[nstrings][n++] = (char)(0xE0 | (cp >> 12));
                                strings[nstrings][n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                                strings[nstrings][n++] = (char)(0x80 | (cp & 0x3F));
                            }
                        } else if (n < CC_STR_LEN - 4) {
                            strings[nstrings][n++] = (char)(0xF0 | (cp >> 18));
                            strings[nstrings][n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                            strings[nstrings][n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                            strings[nstrings][n++] = (char)(0x80 | (cp & 0x3F));
                        }
                    } else if (n < CC_STR_LEN - 1) {
                        strings[nstrings][n++] = (char)ch;
                    }
                } else {
                    /* Store wide character source bytes compactly as UTF-8;
                       cc_str_to_ptr expands them to 2/4-byte units. */
                    if (ch < 0x80) {
                        if (n < CC_STR_LEN - 1) strings[nstrings][n++] = (char)ch;
                    } else if (ch < 0x800) {
                        if (n < CC_STR_LEN - 2) {
                            strings[nstrings][n++] = (char)(0xC0 | (ch >> 6));
                            strings[nstrings][n++] = (char)(0x80 | (ch & 0x3F));
                        }
                    } else if (ch < 0x10000) {
                        if (n < CC_STR_LEN - 3) {
                            strings[nstrings][n++] = (char)(0xE0 | (ch >> 12));
                            strings[nstrings][n++] = (char)(0x80 | ((ch >> 6) & 0x3F));
                            strings[nstrings][n++] = (char)(0x80 | (ch & 0x3F));
                        }
                    } else if (n < CC_STR_LEN - 4) {
                        strings[nstrings][n++] = (char)(0xF0 | (ch >> 18));
                        strings[nstrings][n++] = (char)(0x80 | ((ch >> 12) & 0x3F));
                        strings[nstrings][n++] = (char)(0x80 | ((ch >> 6) & 0x3F));
                        strings[nstrings][n++] = (char)(0x80 | (ch & 0x3F));
                    }
                }
            }
            if (l->pos < l->len) {
                l->pos++; /* closing quote */
            }
            /* Adjacent string literals are concatenated by the compiler
               ("hello " "world").  Skip whitespace/newlines only if another
               quote follows, otherwise leave the lexer position untouched. */
            {
                uint32_t save_pos = l->pos;
                int save_line = l->line;

                while (l->pos < l->len &&
                       (l->src[l->pos] == ' ' || l->src[l->pos] == '\t' ||
                        l->src[l->pos] == '\r' || l->src[l->pos] == '\n')) {
                    if (l->src[l->pos] == '\n') {
                        l->line++;
                    }
                    l->pos++;
                }
                if (l->pos < l->len && l->src[l->pos] == '"') {
                    l->pos++;
                    continue;
                }
                l->pos = save_pos;
                l->line = save_line;
            }
            break;
        }
        strings[nstrings][n] = 0;
        string_kinds[nstrings] = (unsigned char)(t->str_kind ? t->str_kind : 0);
        t->type = TK_STR;
        t->str_index = nstrings;
        nstrings++;
        return;
    }

    /* Character constant: 'A', '\n', '\x41', '\101' -> an integer token. */
    if (c == '\'') {
        int32_t val = 0;
        int nch = 0;

        l->pos++; /* opening quote */
        while (l->pos < l->len && l->src[l->pos] != '\'') {
            int ch;
            if (l->src[l->pos] == '\\') {
                l->pos++;
                ch = lex_escape(l);
            } else {
                ch = (unsigned char)l->src[l->pos++];
            }
            if (nch == 0) val = ch;
            else val = (int32_t)(((uint32_t)val << 8) | (uint32_t)(ch & 0xff));
            nch++;
        }
        if (l->pos < l->len && l->src[l->pos] == '\'') {
            l->pos++; /* closing quote */
        }
        t->type = TK_NUM;
        t->num = val;
        t->lval = val;
        t->is_float = 0;
        t->is_unsigned = 0;
        t->is_long = 0;
        t->int_kind = 0;
        t->flt_kind = 0;
        t->num_base = 10;
        t->dval = (double)val;
        return;
    }

    /* multi character operators first */
    {
        char two[3];
        char three[4];

        two[0] = (char)c;
        two[1] = (char)lex_peek(l, 1);
        two[2] = 0;
        three[0] = (char)c;
        three[1] = (char)lex_peek(l, 1);
        three[2] = (char)lex_peek(l, 2);
        three[3] = 0;

        if (strcmp(three, "<<=") == 0 || strcmp(three, ">>=") == 0) {
            l->pos += 3;
            t->type = TK_PUNCT;
            strcpy(t->text, three);
            return;
        }
        if (strcmp(two, "==") == 0 || strcmp(two, "!=") == 0 ||
            strcmp(two, "<=") == 0 || strcmp(two, ">=") == 0 ||
            strcmp(two, "&&") == 0 || strcmp(two, "||") == 0 ||
            strcmp(two, "++") == 0 || strcmp(two, "--") == 0 ||
            strcmp(two, "+=") == 0 || strcmp(two, "-=") == 0 ||
            strcmp(two, "*=") == 0 || strcmp(two, "/=") == 0 ||
            strcmp(two, "%=") == 0 || strcmp(two, "<<") == 0 ||
            strcmp(two, "&=") == 0 || strcmp(two, "|=") == 0 ||
            strcmp(two, "^=") == 0 ||
            strcmp(two, "->") == 0 || strcmp(two, ">>") == 0) {
            l->pos += 2;
            t->type = TK_PUNCT;
            strcpy(t->text, two);
            return;
        }
    }

    t->type = TK_PUNCT;
    t->text[0] = (char)c;
    t->text[1] = 0;
    l->pos++;
}

static int tok_is(const char *s)
{
    return (lex.current.type == TK_PUNCT || lex.current.type == TK_KEY) &&
           strcmp(lex.current.text, s) == 0;
}

static int tok_is_id(void)
{
    return lex.current.type == TK_ID;
}

static void tok_expect(const char *s)
{
    if (!tok_is(s)) {
        cc_fail("expected token");
        return;
    }
    lex_next(&lex);
}

static void tok_expect_id(char out[CC_NAME_LEN])
{
    if (!tok_is_id()) {
        cc_fail("identifier expected");
        out[0] = 0;
        return;
    }
    strcpy(out, lex.current.text);
    lex_next(&lex);
}

/* ---- AST -------------------------------------------------------------- */

enum {
    ND_NUM = 1,
    ND_STR,
    ND_VAR,
    ND_INDEX,
    ND_ASSIGN,
    ND_BIN,
    ND_UN,
    ND_POST,
    ND_CALL,
    ND_ARGS,
    ND_COND,
    ND_BLOCK,
    ND_EXPR,
    ND_IF,
    ND_WHILE,
    ND_FOR,
    ND_DECL,
    ND_RETURN,
    ND_BREAK,
    ND_CONTINUE,
    ND_EMPTY,
    ND_DEREF,
    ND_ADDR,
    ND_MEMBER,
    ND_INITLIST,
    ND_FUNCPTR,
    ND_CALLPTR,
    ND_DOWHILE,
    ND_SWITCH,
    ND_CASE,
    ND_CALLPTR_EXPR,
    ND_CAST,
    ND_LABEL,
    ND_GOTO,
    ND_COMPLIT
};

typedef struct {
    int16_t op;
    int16_t aux; /* operator code */
    int32_t a;
    int32_t b;
    int32_t c;
    int32_t d; /* next statement in a list */
    int32_t e; /* ND_FOR body (kept apart from the list link) */
} Node;

/*
 * Every value the interpreter handles is a Num: one 32 bit integer, one
 * IEEE double, or a string reference.  kind says which; the payload always
 * lives in "d" (integers are stored exactly, doubles up to 2^53).
 */
#define NUM_INT 0
#define NUM_DBL 1
#define NUM_STR 2
#define NUM_PTR 3
#define NUM_STRUCT 4

typedef struct {
    double d;
    int64_t i;          /* exact integer payload when kind == NUM_INT */
    signed char kind;
    signed char uns;    /* 1 = unsigned integer value */
    signed char ll;     /* 1 = 64-bit integer (long long) */
} Num;

/* Floating point and 64-bit integer literals cannot live in a Node's
   int32 fields. */
static double node_dbl[CC_MAX_NODES];
static int64_t node_i64[CC_MAX_NODES];

static Num num_int(int32_t v)
{
    Num n;

    n.d = (double)v;
    n.i = (int64_t)v;
    n.kind = NUM_INT;
    n.uns = 0;
    n.ll = 0;
    return n;
}

static Num num_uint(uint32_t v)
{
    Num n;

    n.d = (double)v;
    n.i = (int64_t)(uint64_t)v;
    n.kind = NUM_INT;
    n.uns = 1;
    n.ll = 0;
    return n;
}

static Num num_ll(int64_t v)
{
    Num n;

    n.d = (double)v;
    n.i = v;
    n.kind = NUM_INT;
    n.uns = 0;
    n.ll = 1;
    return n;
}

static Num num_ull(uint64_t v)
{
    Num n;

    n.d = (double)v;
    n.i = (int64_t)v;
    n.kind = NUM_INT;
    n.uns = 1;
    n.ll = 1;
    return n;
}

static Num num_dbl(double v)
{
    Num n;

    n.d = v;
    n.i = 0;
    n.kind = NUM_DBL;
    n.uns = 0;
    n.ll = 0;
    return n;
}

static Num num_str(int index)
{
    Num n;

    n.d = (double)index;
    n.i = index;
    n.kind = NUM_STR;
    n.uns = 0;
    n.ll = 0;
    return n;
}

static Num num_ptr(int32_t addr)
{
    Num n;

    n.d = (double)addr;
    n.i = addr;
    n.kind = NUM_PTR;
    n.uns = 0;
    n.ll = 0;
    return n;
}

static Num num_struct(int32_t addr)
{
    Num n;

    n.d = (double)addr;
    n.i = addr;
    n.kind = NUM_STRUCT;
    n.uns = 0;
    n.ll = 0;
    return n;
}

static int32_t num_to_int(Num n)
{
    if (n.kind == NUM_INT) {
        if (n.uns && !n.ll) {
            return (int32_t)(uint32_t)n.i;
        }
        return (int32_t)n.i;
    }
    return (int32_t)n.d;
}

static int64_t num_to_ll(Num n)
{
    if (n.kind == NUM_INT) {
        return n.i;
    }
    return (int64_t)n.d;
}

static uint64_t num_to_ull(Num n)
{
    if (n.kind == NUM_INT) {
        if (n.uns && !n.ll) {
            return (uint64_t)(uint32_t)n.i;
        }
        return (uint64_t)n.i;
    }
    return (uint64_t)n.d;
}

static double num_to_double(Num n)
{
    if (n.kind == NUM_INT) {
        if (n.uns) {
            return (double)num_to_ull(n);
        }
        return (double)n.i;
    }
    return n.d;
}

static int num_truth(Num n)
{
    if (n.kind == NUM_INT) {
        return n.i != 0;
    }
    if (n.kind == NUM_STR) {
        return 1;
    }
    return n.d != 0.0;
}


/* ------------------------------------------------------------------ *
 * Type system.  Every variable and every expression node carries one of
 * these; a runtime Num only says which kind of value it holds, because
 * the interpreter is statically typed.
 * ------------------------------------------------------------------ */
#define TK_INT    0
#define TK_DBL    1
#define TK_PTR    2
#define TK_STRUCT 3
#define TK_FUNC   4
#define TK_VOID   5
#define TK_CHAR   6   /* 1-byte character; char arrays/strings are byte buffers */
#define TK_LLONG  7   /* long long / unsigned long long: 8-byte integer */
#define TK_SHORT  8   /* 16-bit short / unsigned short */
#define TK_FLOAT  9   /* 32-bit float (stored rounded, computed as double) */
#define TK_BITINT 10  /* C23 _BitInt(N), sid holds the bit width (<= 64) */
#define TK_AUTO   11  /* C23 auto type placeholder during parsing */
#define CC_MAX_DIMS 8

#define CC_MAX_FIELDS  56
#define CC_MAX_STRUCTS 48

typedef struct {
    signed char kind;
    signed char dims;      /* array dimensions, 0 = scalar */
    short dim[CC_MAX_DIMS];
    short sid;             /* struct id / bit width for TK_BITINT */
    signed char star;      /* pointer depth: 1 = T*, 2 = T** */
    signed char pkind;     /* ultimate pointee, TK_PTR only */
    signed char pdims;
    short pdim[CC_MAX_DIMS];
    short psid;
    signed char uns;       /* 1 = unsigned integer */
    signed char is_bool;   /* distinct from unsigned char for store normalisation */
} Type;

typedef struct {
    char name[CC_NAME_LEN];
    int  size;
    int  nfields;
    int  is_union;
    int  align;
    char fname[CC_MAX_FIELDS][CC_NAME_LEN];
    int  foff[CC_MAX_FIELDS];
    int  bitw[CC_MAX_FIELDS];   /* -1 = normal field, else bit width */
    int  bito[CC_MAX_FIELDS];   /* bit offset inside the 4-byte unit */
    Type ftype[CC_MAX_FIELDS];
} StructDef;

static StructDef structs[CC_MAX_STRUCTS];
static int nstructs;

#define CC_MAX_TYPEDEFS 192
typedef struct {
    char name[CC_NAME_LEN];
    Type type;
} Typedef;
static Typedef typedefs[CC_MAX_TYPEDEFS];
static int ntypedefs;

#define CC_MAX_ENUMS 768
typedef struct {
    char name[CC_NAME_LEN];
    int  value;
} EnumConst;
static EnumConst enum_consts[CC_MAX_ENUMS];
static int nenum_consts;

static int find_enum(const char *name)
{
    int i;

    for (i = 0; i < nenum_consts; i++) {
        if (strcmp(enum_consts[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static int add_enum(const char *name, int value)
{
    int i;

    for (i = 0; i < nenum_consts; i++) {
        if (strcmp(enum_consts[i].name, name) == 0) {
            enum_consts[i].value = value;
            return i;
        }
    }
    if (nenum_consts >= CC_MAX_ENUMS) {
        cc_fail("too many enum constants");
        return -1;
    }
    strcpy(enum_consts[nenum_consts].name, name);
    enum_consts[nenum_consts].value = value;
    return nenum_consts++;
}

static int find_typedef(const char *name)
{
    int i;

    for (i = 0; i < ntypedefs; i++) {
        if (strcmp(typedefs[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static int add_typedef(const char *name, const Type *t)
{
    int i;

    for (i = 0; i < ntypedefs; i++) {
        if (strcmp(typedefs[i].name, name) == 0) {
            typedefs[i].type = *t;
            return i;
        }
    }
    if (ntypedefs >= CC_MAX_TYPEDEFS) {
        cc_fail("too many typedefs");
        return -1;
    }
    strcpy(typedefs[ntypedefs].name, name);
    typedefs[ntypedefs].type = *t;
    return ntypedefs++;
}

/* Array extents can be expressions, so the parser parks their nodes here;
   the real extent is worked out when the declaration runs. */
static int node_extra[CC_MAX_NODES][CC_MAX_DIMS];

/* ------------------------------------------------------------------ *
 * Memory.  Everything whose address can be taken lives here: statics
 * grow up from zero, locals grow up from CC_STATIC_END, the heap grows
 * down from the top.  Address 0 is NULL.
 * ------------------------------------------------------------------ */
#define CC_MEM_SIZE   (2 * 1024 * 1024)
#define CC_STATIC_END (512 * 1024)
#define CC_STACK_END  (1280 * 1024)    /* locals live between the two */
#define CC_HEAP_START (1280 * 1024)    /* malloc owns the top part */

static unsigned char cc_mem[CC_MEM_SIZE];
static int static_used = 16;
static int stack_used  = CC_STATIC_END;

/* Struct returns need somewhere to live after the callee's frame is gone.
   Four rotating slots sit just below the stack area. */
#define CC_RET_SLOTS 8
#define CC_RET_SLOT  256
#define CC_STATIC_LIMIT (CC_STATIC_END - CC_RET_SLOTS * CC_RET_SLOT)
static int ret_slot;

static int base_size(int kind, int sid)
{
    switch (kind) {
    case TK_DBL:
        return 8;
    case TK_LLONG:
        return 8;
    case TK_CHAR:
        return 1;
    case TK_SHORT:
        return 2;
    case TK_FLOAT:
        return 4;
    case TK_BITINT: {
        int w = sid;
        if (w <= 8) return 1;
        if (w <= 16) return 2;
        if (w <= 32) return 4;
        return 8;
    }
    case TK_STRUCT:
        return (sid >= 0 && sid < nstructs) ? structs[sid].size : 0;
    case TK_VOID:
        return 1;
    default:
        return 4;
    }
}

static int type_size(const Type *t)
{
    int n = base_size(t->kind, t->sid);
    int i;

    for (i = 0; i < t->dims; i++) {
        n *= t->dim[i];
    }
    return n;
}

/* Bytes between two neighbouring objects of what a pointer points at. */
static int ptr_step(const Type *t)
{
    int n;

    if (t->kind == TK_PTR && t->star > 1) {
        return 4;
    }
    n = base_size(t->pkind, t->psid);
    int i;

    for (i = 0; i < t->pdims; i++) {
        n *= t->pdim[i];
    }
    return n;
}

/* Bytes between a[i] and a[i + 1] with "level" dimensions already eaten. */
static int array_step(const Type *t, int level)
{
    int n = base_size(t->kind, t->sid);
    int i;

    for (i = level + 1; i < t->dims; i++) {
        n *= t->dim[i];
    }
    return n;
}

static int mem_ok(int addr, int size)
{
    if (addr <= 0 || addr + size > CC_MEM_SIZE) {
        cc_fail("bad memory access (null or wild pointer)");
        return 0;
    }
    return 1;
}

static Num mem_load(int addr, const Type *t)
{
    int32_t iv;
    double dv;

    if (t->dims > 0) {
        return num_ptr(addr);          /* an array decays to its address */
    }
    switch (t->kind) {
    case TK_DBL:
        if (!mem_ok(addr, 8)) {
            return num_int(0);
        }
        memcpy(&dv, cc_mem + addr, 8);
        return num_dbl(dv);
    case TK_FLOAT: {
        float fv;

        if (!mem_ok(addr, 4)) {
            return num_int(0);
        }
        memcpy(&fv, cc_mem + addr, 4);
        return num_dbl((double)fv);
    }
    case TK_SHORT: {
        int16_t sv;
        uint16_t uv;

        if (!mem_ok(addr, 2)) {
            return num_int(0);
        }
        if (t->uns) {
            memcpy(&uv, cc_mem + addr, 2);
            return num_int((int)uv);
        }
        memcpy(&sv, cc_mem + addr, 2);
        return num_int((int)sv);
    }
    case TK_BITINT: {
        int sz = base_size(TK_BITINT, t->sid);
        int w = t->sid;
        uint64_t uv = 0;
        int64_t sv;
        int k;

        if (!mem_ok(addr, sz)) {
            return num_int(0);
        }
        for (k = sz - 1; k >= 0; k--) {
            uv = (uv << 8) | cc_mem[addr + k];
        }
        if (w < 64) {
            uint64_t mask = (1ULL << w) - 1ULL;

            uv &= mask;
            if (!t->uns && (uv & (1ULL << (w - 1)))) {
                sv = (int64_t)(uv | ~mask);
                return num_ll(sv);
            }
        }
        if (t->uns) {
            return num_ull(uv);
        }
        sv = (int64_t)uv;
        return num_ll(sv);
    }
    case TK_LLONG: {
        int64_t qv;

        if (!mem_ok(addr, 8)) {
            return num_int(0);
        }
        memcpy(&qv, cc_mem + addr, 8);
        return t->uns ? num_ull((uint64_t)qv) : num_ll(qv);
    }
    case TK_PTR:
        if (!mem_ok(addr, 4)) {
            return num_int(0);
        }
        memcpy(&iv, cc_mem + addr, 4);
        return num_ptr(iv);
    case TK_CHAR: {
        unsigned char b;

        if (!mem_ok(addr, 1)) {
            return num_int(0);
        }
        b = (unsigned char)cc_mem[addr];
        if (t->uns) {
            return num_int((int)b);
        }
        return num_int((int)(signed char)b);   /* signed char sign-extends */
    }
    case TK_STRUCT:
        return num_struct(addr);
    default: {
        Num r;

        if (!mem_ok(addr, 4)) {
            return num_int(0);
        }
        memcpy(&iv, cc_mem + addr, 4);
        r = num_int(iv);
        r.uns = t->uns;
        return r;
    }
    }
}


/* String literals live in the strings[] table, but C treats them as char
   arrays in the interpreter's memory.  Copy each literal into static memory
   once on first use and cache its address so loops do not leak. */
static int str_lit_ptr[CC_MAX_STRINGS];

static int cc_str_to_ptr(int idx)
{
    int n;
    int p;

    if (idx < 0 || idx >= nstrings) {
        return 0;
    }
    if (str_lit_ptr[idx] != 0) {
        return str_lit_ptr[idx];
    }
    {
        int kind = (idx < CC_MAX_STRINGS) ? string_kinds[idx] : 0;
        int width = (kind == 2) ? 2 : (kind == 3 || kind == 4) ? 4 : 1;
        if (width == 1) {
            n = (int)strlen(strings[idx]) + 1;
            if (static_used + n > CC_STATIC_LIMIT) {
                cc_fail("out of static memory for string literal");
                return 0;
            }
            p = static_used;
            static_used += n;
            memcpy(cc_mem + p, strings[idx], (size_t)n);
            str_lit_ptr[idx] = p;
            return p;
        } else {
            const unsigned char *s = (const unsigned char *)strings[idx];
            int nc = 0;
            int total;
            int i, o;
            /* decode UTF-8 to code points and store wide units */
            while (*s) {
                uint32_t cp = 0;
                int extra = 0;
                if (*s < 0x80) { cp = *s; extra = 0; }
                else if ((*s & 0xE0) == 0xC0) { cp = *s & 0x1F; extra = 1; }
                else if ((*s & 0xF0) == 0xE0) { cp = *s & 0x0F; extra = 2; }
                else { cp = *s & 0x07; extra = 3; }
                s++;
                while (extra-- > 0 && *s) { cp = (cp << 6) | (*s & 0x3F); s++; }
                if (width == 2) total = (nc + 1) * 2;
                else total = (nc + 1) * 4;
                if (static_used + total > CC_STATIC_LIMIT) {
                    cc_fail("out of static memory for string literal");
                    return 0;
                }
                /* store incrementally in a temporary region? simple: defer */
                nc++;
            }
            total = (nc + 1) * width;
            if (static_used + total > CC_STATIC_LIMIT) {
                cc_fail("out of static memory for string literal");
                return 0;
            }
            p = static_used;
            static_used += total;
            memset(cc_mem + p, 0, total);
            s = (const unsigned char *)strings[idx];
            o = 0;
            for (i = 0; i < nc; i++) {
                uint32_t cp = 0;
                int extra = 0;
                if (*s < 0x80) { cp = *s; extra = 0; }
                else if ((*s & 0xE0) == 0xC0) { cp = *s & 0x1F; extra = 1; }
                else if ((*s & 0xF0) == 0xE0) { cp = *s & 0x0F; extra = 2; }
                else { cp = *s & 0x07; extra = 3; }
                s++;
                while (extra-- > 0 && *s) { cp = (cp << 6) | (*s & 0x3F); s++; }
                if (width == 2) {
                    uint16_t u16 = (uint16_t)cp;
                    memcpy(cc_mem + p + o, &u16, 2);
                } else {
                    uint32_t u32 = cp;
                    memcpy(cc_mem + p + o, &u32, 4);
                }
                o += width;
            }
            str_lit_ptr[idx] = p;
            return p;
        }
    }
}

/* ------------------------------------------------------------------ *
 * A tiny first-fit heap, so malloc() can be real instead of a stub.
 * Every block starts with an 8 byte header; free blocks merge.
 * ------------------------------------------------------------------ */
typedef struct {
    int size;
    int used;
} HeapHdr;

static void heap_init(void)
{
    HeapHdr h;

    h.size = CC_MEM_SIZE - CC_HEAP_START - (int)sizeof(HeapHdr);
    h.used = 0;
    memcpy(cc_mem + CC_HEAP_START, &h, sizeof(h));
}

static int heap_alloc(int n)
{
    int p = CC_HEAP_START;
    int hdr = (int)sizeof(HeapHdr);

    if (n <= 0) {
        n = 1;
    }
    n = (n + 7) & ~7;
    while (p + hdr <= CC_MEM_SIZE) {
        HeapHdr h;

        memcpy(&h, cc_mem + p, sizeof(h));
        if (h.size <= 0) {
            break;
        }
        if (!h.used && h.size >= n) {
            int rest = h.size - n;

            if (rest >= hdr + 8) {
                HeapHdr nh;

                nh.size = rest - hdr;
                nh.used = 0;
                h.size = n;
                memcpy(cc_mem + p, &h, sizeof(h));
                memcpy(cc_mem + p + hdr + n, &nh, sizeof(nh));
            }
            h.used = 1;
            memcpy(cc_mem + p, &h, sizeof(h));
            return p + hdr;
        }
        p += hdr + h.size;
    }
    cc_fail("out of heap memory");
    return 0;
}

static void heap_free(int addr)
{
    int p = CC_HEAP_START;
    int hdr = (int)sizeof(HeapHdr);
    int target = addr - hdr;

    while (p + hdr <= CC_MEM_SIZE) {
        HeapHdr h;

        memcpy(&h, cc_mem + p, sizeof(h));
        if (h.size <= 0) {
            return;
        }
        if (p == target) {
            h.used = 0;
            memcpy(cc_mem + p, &h, sizeof(h));
            break;
        }
        p += hdr + h.size;
    }

    /* merge every pair of neighbouring free blocks */
    p = CC_HEAP_START;
    while (p + hdr <= CC_MEM_SIZE) {
        HeapHdr h;

        memcpy(&h, cc_mem + p, sizeof(h));
        if (h.size <= 0) {
            return;
        }
        if (!h.used && p + hdr + h.size + hdr <= CC_MEM_SIZE) {
            HeapHdr nx;

            memcpy(&nx, cc_mem + p + hdr + h.size, sizeof(nx));
            if (nx.size > 0 && !nx.used) {
                h.size += hdr + nx.size;
                memcpy(cc_mem + p, &h, sizeof(h));
                continue;          /* try to swallow the next one too */
            }
        }
        p += hdr + h.size;
    }
}

static void mem_store(int addr, const Type *t, Num v)
{
    int32_t iv = 0;
    double dv;

    if (t->dims > 0) {
        cc_fail("cannot assign to an array");
        return;
    }
    switch (t->kind) {
    case TK_DBL:
        if (!mem_ok(addr, 8)) {
            return;
        }
        dv = (v.kind == NUM_DBL) ? v.d : num_to_double(v);
        memcpy(cc_mem + addr, &dv, 8);
        return;
    case TK_FLOAT: {
        float fv;

        if (!mem_ok(addr, 4)) {
            return;
        }
        dv = (v.kind == NUM_DBL) ? v.d : num_to_double(v);
        fv = (float)dv;
        memcpy(cc_mem + addr, &fv, 4);
        return;
    }
    case TK_SHORT: {
        int32_t sv;
        uint16_t uv;

        if (!mem_ok(addr, 2)) {
            return;
        }
        if (v.kind == NUM_DBL || v.kind == NUM_PTR) {
            sv = (int32_t)v.d;
        } else {
            sv = num_to_int(v);
        }
        if (t->uns) {
            uv = (uint16_t)sv;
            memcpy(cc_mem + addr, &uv, 2);
        } else {
            int16_t s16 = (int16_t)sv;
            memcpy(cc_mem + addr, &s16, 2);
        }
        return;
    }
    case TK_BITINT: {
        int sz = base_size(TK_BITINT, t->sid);
        int w = t->sid;
        uint64_t uv;
        int k;

        if (!mem_ok(addr, sz)) {
            return;
        }
        if (v.kind == NUM_DBL) {
            uv = (uint64_t)(int64_t)v.d;
        } else {
            uv = num_to_ull(v);
        }
        if (w < 64) {
            uv &= (1ULL << w) - 1ULL;
        }
        for (k = 0; k < sz; k++) {
            cc_mem[addr + k] = (unsigned char)(uv >> (8 * k));
        }
        return;
    }
    case TK_LLONG: {
        int64_t qv;

        if (!mem_ok(addr, 8)) {
            return;
        }
        if (v.kind == NUM_DBL) {
            qv = (int64_t)v.d;
        } else {
            qv = num_to_ll(v);
        }
        memcpy(cc_mem + addr, &qv, 8);
        return;
    }
    case TK_PTR:
        if (!mem_ok(addr, 4)) {
            return;
        }
        iv = (int32_t)v.d;
        memcpy(cc_mem + addr, &iv, 4);
        return;
    case TK_STRUCT: {
        int size = type_size(t);

        if (v.kind != NUM_STRUCT) {
            cc_fail("struct assignment needs a struct value");
            return;
        }
        if (!mem_ok(addr, size) || !mem_ok((int)v.d, size)) {
            return;
        }
        memcpy(cc_mem + addr, cc_mem + (int)v.d, size);
        return;
    }
    case TK_CHAR: {
        int32_t cv;

        if (!mem_ok(addr, 1)) {
            return;
        }
        if (t->is_bool) {
            cc_mem[addr] = (char)(num_truth(v) ? 1 : 0);
            return;
        }
        if (v.kind == NUM_DBL || v.kind == NUM_PTR) {
            cv = (int32_t)v.d;
        } else {
            cv = num_to_int(v);
        }
        cc_mem[addr] = (char)(cv & 0xFF);
        return;
    }
    default:
        if (!mem_ok(addr, 4)) {
            return;
        }
        if (v.kind == NUM_DBL || v.kind == NUM_PTR) {
            iv = (int32_t)v.d;         /* float to int truncates, as in C */
        } else {
            iv = num_to_int(v);
        }
        memcpy(cc_mem + addr, &iv, 4);
        return;
    }
}

/* Write a value into a bitfield (read-modify-write the 4-byte unit). */
static void bit_store(int addr, int sid, int fi, Num v)
{
    int32_t raw = 0;
    uint32_t mask;
    int32_t val;
    int bw = structs[sid].bitw[fi];
    int bo = structs[sid].bito[fi];

    if (bw <= 0 || bw > 32) {
        return;
    }
    memcpy(&raw, cc_mem + addr, 4);
    mask = ((1u << bw) - 1) << bo;
    val = num_to_int(v) & (int32_t)((1u << bw) - 1);
    raw = (int32_t)(((uint32_t)raw & ~mask) | ((uint32_t)val << bo));
    memcpy(cc_mem + addr, &raw, 4);
}

static int32_t bit_load(int addr, int sid, int fi)
{
    int32_t raw = 0;
    int32_t v;
    int bw = structs[sid].bitw[fi];
    int bo = structs[sid].bito[fi];

    memcpy(&raw, cc_mem + addr, 4);
    v = (raw >> bo) & (int32_t)((1u << bw) - 1);
    if (!structs[sid].ftype[fi].uns && bw < 32 && (v & (1 << (bw - 1)))) {
        v -= (1 << bw);
    }
    return v;
}

static Node nodes[CC_MAX_NODES];
static int nnodes;

/* Static type of every expression node; pointer arithmetic and struct
   members both need it, and working it out once beats guessing later. */
static Type node_type[CC_MAX_NODES];

static int node_new(int op)
{
    if (nnodes >= CC_MAX_NODES) {
        cc_fail("program too large");
        return 0;
    }
    memset(&nodes[nnodes], 0, sizeof(nodes[0]));
    node_i64[nnodes] = 0;
    nodes[nnodes].op = (int16_t)op;
    return nnodes++;
}

static Num arith(char op, Num x, Num y);
static int num_truth(Num v);

#define CC_MAX_CONSTS 384
static char const_names[CC_MAX_CONSTS][CC_NAME_LEN];
static Type const_types[CC_MAX_CONSTS];
static Num  const_vals[CC_MAX_CONSTS];
static int  nconsts;

static int find_const(const char *name)
{
    int i;
    for (i = nconsts - 1; i >= 0; i--) {
        if (strcmp(const_names[i], name) == 0) {
            return i;
        }
    }
    return -1;
}

static void add_const_value(const char *name, const Type *t, Num v)
{
    int i;
    for (i = 0; i < nconsts; i++) {
        if (strcmp(const_names[i], name) == 0) {
            const_types[i] = *t;
            const_vals[i] = v;
            return;
        }
    }
    if (nconsts >= CC_MAX_CONSTS) {
        cc_fail("too many constexpr constants");
        return;
    }
    strcpy(const_names[nconsts], name);
    const_types[nconsts] = *t;
    const_vals[nconsts] = v;
    nconsts++;
}

static int const_eval_node(int n, Num *out);
static Num const_cast_num(Num v, const Type *t)
{
    if (t->kind == TK_DBL || t->kind == TK_FLOAT) {
        if (v.kind == NUM_DBL) return v;
        return num_dbl(num_to_double(v));
    }
    if (t->kind == TK_LLONG || t->kind == TK_BITINT) {
        int64_t q = (v.kind == NUM_DBL) ? (int64_t)v.d : num_to_ll(v);
        uint64_t uv = (uint64_t)q;
        if (t->kind == TK_BITINT && t->sid > 0 && t->sid < 64) {
            uint64_t mask = (1ULL << t->sid) - 1ULL;
            uv &= mask;
            if (!t->uns && (uv & (1ULL << (t->sid - 1)))) q = (int64_t)(uv | ~mask);
            else q = (int64_t)uv;
        } else q = (int64_t)uv;
        return t->uns ? num_ull(uv) : num_ll(q);
    }
    if (t->kind == TK_SHORT) {
        int32_t iv = (v.kind == NUM_DBL) ? (int32_t)v.d : num_to_int(v);
        return t->uns ? num_int((int)(uint16_t)iv) : num_int((int)(int16_t)iv);
    }
    if (t->kind == TK_CHAR) {
        int32_t iv = (v.kind == NUM_DBL) ? (int32_t)v.d : num_to_int(v);
        if (t->is_bool) return num_int(num_truth(v) ? 1 : 0);
        if (t->uns) return num_int((int)(unsigned char)iv);
        return num_int((int)(signed char)iv);
    }
    {
        int32_t iv = (v.kind == NUM_DBL) ? (int32_t)v.d
                    : (v.kind == NUM_INT && v.ll) ? (int32_t)v.i : num_to_int(v);
        return t->uns ? num_uint((uint32_t)iv) : num_int(iv);
    }
}

static int const_eval_node(int n, Num *out)
{
    if (n <= 0) return 0;
    switch (nodes[n].op) {
    case ND_NUM:
        if (nodes[n].aux == 1) { *out = num_dbl(node_dbl[n]); return 1; }
        if (nodes[n].aux == 2) { *out = num_uint((uint32_t)nodes[n].a); return 1; }
        if (nodes[n].aux == 3) { *out = num_ptr(0); return 1; }
        if (nodes[n].aux == 4) { *out = num_ll(node_i64[n]); return 1; }
        if (nodes[n].aux == 5) { *out = num_ull((uint64_t)node_i64[n]); return 1; }
        *out = num_int(nodes[n].a);
        return 1;
    case ND_CAST: {
        Num v;
        if (!const_eval_node(nodes[n].a, &v)) return 0;
        *out = const_cast_num(v, &node_type[n]);
        return 1;
    }
    case ND_UN: {
        Num v;
        char op = (char)nodes[n].a;
        if (!const_eval_node(nodes[n].b, &v)) return 0;
        if (op == 1 || op == 2) {
            *out = arith('+', v, num_int(op == 1 ? 1 : -1));
            return 1;
        }
        if (op == '!') { *out = num_int(num_truth(v) ? 0 : 1); return 1; }
        if (op == '~') { *out = num_int(~num_to_int(v)); return 1; }
        if (op == '-') {
            if (v.kind == NUM_DBL) *out = num_dbl(-v.d);
            else if (v.kind == NUM_INT && v.ll) *out = v.uns ? num_ull((uint64_t)0 - (uint64_t)v.i) : num_ll(-v.i);
            else *out = num_int(-num_to_int(v));
            return 1;
        }
        *out = v;
        return 1;
    }
    case ND_BIN: {
        Num a, b, r;
        char op = (char)nodes[n].a;
        if (op == 'A') {
            if (!const_eval_node(nodes[n].b, &a)) return 0;
            if (!num_truth(a)) { *out = num_int(0); return 1; }
            if (!const_eval_node(nodes[n].c, &b)) return 0;
            *out = num_int(num_truth(b) ? 1 : 0);
            return 1;
        }
        if (op == 'O') {
            if (!const_eval_node(nodes[n].b, &a)) return 0;
            if (num_truth(a)) { *out = num_int(1); return 1; }
            if (!const_eval_node(nodes[n].c, &b)) return 0;
            *out = num_int(num_truth(b) ? 1 : 0);
            return 1;
        }
        if (!const_eval_node(nodes[n].b, &a)) return 0;
        if (!const_eval_node(nodes[n].c, &b)) return 0;
        if (op == ',') { *out = b; return 1; }
        if (op >= 0x61 && op <= 0x66) {
            double da = num_to_double(a), db = num_to_double(b);
            int cmp = 0;
            if (a.kind == NUM_DBL || b.kind == NUM_DBL) {
                cmp = (op == 0x61) ? da < db : (op == 0x62) ? da <= db :
                      (op == 0x63) ? da > db : (op == 0x64) ? da >= db :
                      (op == 0x65) ? da == db : da != db;
            } else if ((a.kind == NUM_INT && a.ll) || (b.kind == NUM_INT && b.ll)) {
                int uns = (a.kind == NUM_INT && a.ll && a.uns) || (b.kind == NUM_INT && b.ll && b.uns);
                if (uns) {
                    uint64_t ua = num_to_ull(a), ub = num_to_ull(b);
                    cmp = (op == 0x61) ? ua < ub : (op == 0x62) ? ua <= ub :
                          (op == 0x63) ? ua > ub : (op == 0x64) ? ua >= ub :
                          (op == 0x65) ? ua == ub : ua != ub;
                } else {
                    int64_t sa = num_to_ll(a), sb = num_to_ll(b);
                    cmp = (op == 0x61) ? sa < sb : (op == 0x62) ? sa <= sb :
                          (op == 0x63) ? sa > sb : (op == 0x64) ? sa >= sb :
                          (op == 0x65) ? sa == sb : sa != sb;
                }
            } else {
                int uns = a.uns || b.uns;
                if (uns) {
                    uint32_t ua = (uint32_t)num_to_int(a), ub = (uint32_t)num_to_int(b);
                    cmp = (op == 0x61) ? ua < ub : (op == 0x62) ? ua <= ub :
                          (op == 0x63) ? ua > ub : (op == 0x64) ? ua >= ub :
                          (op == 0x65) ? ua == ub : ua != ub;
                } else {
                    int32_t sa = num_to_int(a), sb = num_to_int(b);
                    cmp = (op == 0x61) ? sa < sb : (op == 0x62) ? sa <= sb :
                          (op == 0x63) ? sa > sb : (op == 0x64) ? sa >= sb :
                          (op == 0x65) ? sa == sb : sa != sb;
                }
            }
            *out = num_int(cmp ? 1 : 0);
            return 1;
        }
        r = arith(op, a, b);
        if (cc_err) return 0;
        *out = r;
        return 1;
    }
    case ND_COND: {
        Num c;
        if (!const_eval_node(nodes[n].a, &c)) return 0;
        return const_eval_node(num_truth(c) ? nodes[n].b : nodes[n].c, out);
    }
    default:
        return 0;
    }
}


/* ---- symbol tables ---------------------------------------------------- */

typedef struct {
    char name[CC_NAME_LEN];
    Type  types[CC_MAX_VARS];
    int   addr[CC_MAX_VARS];     /* byte address in cc_mem, 0 = not live */
    int   stack_base;            /* stack_used when the frame was entered */
    int   nvars;
} Frame;

typedef struct {
    char name[CC_NAME_LEN];
    int nparams;
    int nvars;
    int body;
    int used;
    int is_variadic;
    Type ret_type;
} Function;

static Function funcs[CC_MAX_FUNCS];
static int nfuncs;

static char param_names[CC_MAX_FUNCS][CC_MAX_PARAMS][CC_NAME_LEN];
static char var_names[CC_MAX_FUNCS][CC_MAX_VARS][CC_NAME_LEN];

/* Declared type of each slot; array extents are filled in when the
   declaration actually runs, so every frame keeps its own copy. */
static Type var_type[CC_MAX_FUNCS][CC_MAX_VARS];
static int  static_local_addr[CC_MAX_FUNCS][CC_MAX_VARS];

static char global_names[CC_MAX_GLOBALS][CC_NAME_LEN];
static Type global_type[CC_MAX_GLOBALS];
static int  global_addr[CC_MAX_GLOBALS];
static int  nglobals;

static Function *parsing; /* function being parsed (0 = top level) */

static int resolve_function(const char *name);
static int parse_callptr(const char *name, int slot, int is_global);
static int parse_enum_def(void);
static int enum_def_ahead(void);
static Num call_index(int index, int nargs, const Num *args);
static int parse_assign(void);
static Num eval(int node);
static void init_fill(int addr, const Type *t, int list, int *k, int total);
static void init_struct(int addr, int sid, int list);
static int parse_init_list(const Type *t);

static unsigned char parse_var_active[CC_MAX_VARS];
static int parse_scope_depth;

static int find_var_local(const char *name)
{
    int i;

    if (parsing == 0) {
        return -1;
    }
    for (i = parsing->nvars - 1; i >= 0; i--) {
        if (parse_var_active[i] &&
            strcmp(var_names[parsing - funcs][i], name) == 0) {
            return i;
        }
    }
    return -1;
}

static int find_or_add_var(const char *name, int is_global)
{
    int i;

    if (!is_global && parsing != 0) {
        int slot = find_var_local(name);

        if (slot >= 0) {
            return slot;
        }
        if (parsing->nvars >= CC_MAX_VARS) {
            cc_fail("too many variables");
            return 0;
        }
        slot = parsing->nvars++;
        strcpy(var_names[parsing - funcs][slot], name);
        parse_var_active[slot] = 1;
        return slot;
    }

    for (i = 0; i < nglobals; i++) {
        if (strcmp(global_names[i], name) == 0) {
            return i;
        }
    }
    if (nglobals >= CC_MAX_GLOBALS) {
        cc_fail("too many globals");
        return 0;
    }
    strcpy(global_names[nglobals], name);
    global_type[nglobals].kind = TK_INT;
    global_type[nglobals].dims = 0;
    global_addr[nglobals] = 0;
    return nglobals++;
}

static int declare_var(const char *name, int is_global)
{
    int i;
    int slot;

    if (!is_global && parsing != 0) {
        if (parsing->nvars >= CC_MAX_VARS) {
            cc_fail("too many variables");
            return 0;
        }
        slot = parsing->nvars++;
        strcpy(var_names[parsing - funcs][slot], name);
        parse_var_active[slot] = 1;
        return slot;
    }
    for (i = 0; i < nglobals; i++) {
        if (strcmp(global_names[i], name) == 0) {
            return i;
        }
    }
    if (nglobals >= CC_MAX_GLOBALS) {
        cc_fail("too many globals");
        return 0;
    }
    strcpy(global_names[nglobals], name);
    global_type[nglobals].kind = TK_INT;
    global_type[nglobals].dims = 0;
    global_addr[nglobals] = 0;
    return nglobals++;
}

/*
 * A name used in an expression: the innermost local wins, then a global;
 * an unknown name becomes a global (C style implicit definition).
 */
static int lookup_symbol(const char *name, int *is_global)
{
    int i;

    if (parsing != 0) {
        int slot = find_var_local(name);

        if (slot >= 0) {
            *is_global = 0;
            return slot;
        }
    }
    for (i = 0; i < nglobals; i++) {
        if (strcmp(global_names[i], name) == 0) {
            *is_global = 1;
            return i;
        }
    }
    *is_global = 1;
    return find_or_add_var(name, 1);
}

/* ---- parser ----------------------------------------------------------- */

/* ---- parser ----------------------------------------------------------- */

static int parse_expr(void);
static int is_type_start(void);
static void parse_typedef(void);
static int parse_type(Type *t);

static Type *sym_type(int slot, int is_global)
{
    static Type none;

    none.kind = TK_INT;
    if (is_global || parsing == 0) {
        if (slot < 0 || slot >= nglobals) {
            return &none;
        }
        return &global_type[slot];
    }
    if (slot < 0 || slot >= CC_MAX_VARS) {
        return &none;
    }
    return &var_type[parsing - funcs][slot];
}

static Type type_ptr_to(const Type *t)
{
    Type p;

    memset(&p, 0, sizeof(p));
    p.kind = TK_PTR;
    if (t->kind == TK_PTR) {
        p.star = (signed char)(t->star + 1);
        p.pkind = t->pkind;
        p.psid = t->psid;
        p.pdims = t->pdims;
        for (int pi = 0; pi < CC_MAX_DIMS; pi++) p.pdim[pi] = t->pdim[pi];
        return p;
    }
    p.star = 1;
    p.pkind = t->kind;
    p.psid = t->sid;
    p.uns = t->uns;
    p.pdims = t->dims;
    for (int pi = 0; pi < CC_MAX_DIMS; pi++) p.pdim[pi] = t->dim[pi];
    return p;
}

static Type type_deref(const Type *t)
{
    Type r;

    memset(&r, 0, sizeof(r));
    if (t->kind == TK_PTR && t->star > 1) {
        r = *t;
        r.star = (signed char)(t->star - 1);
        return r;
    }
    r.kind = t->kind == TK_PTR ? t->pkind : t->kind;
    r.sid = t->psid;
    r.uns = t->uns;
    r.dims = t->pdims;
    for (int pi = 0; pi < CC_MAX_DIMS; pi++) r.dim[pi] = t->pdim[pi];
    return r;
}

static Type type_index(const Type *t)
{
    Type r = *t;

    r.dims = (signed char)(t->dims - 1);
    for (int pi = 0; pi + 1 < CC_MAX_DIMS; pi++) r.dim[pi] = t->dim[pi + 1];
    r.dim[CC_MAX_DIMS - 1] = 0;
    return r;
}

/* Array name decays to a pointer to its first element: char[16] -> char*,
 * int[2][3] -> int(*)[3].  Non-arrays are returned unchanged. */
static Type type_decay(const Type *t)
{
    if (t->dims > 0) {
        Type elem = type_index(t);

        return type_ptr_to(&elem);
    }
    return *t;
}

static int type_same(const Type *a, const Type *b)
{
    int i;

    if (a->kind != b->kind || a->dims != b->dims || a->uns != b->uns) {
        return 0;
    }
    if (a->kind == TK_PTR) {
        if (a->star != b->star || a->pkind != b->pkind ||
            a->psid != b->psid || a->pdims != b->pdims) {
            return 0;
        }
        for (i = 0; i < a->pdims && i < CC_MAX_DIMS; i++) {
            if (a->pdim[i] != b->pdim[i]) {
                return 0;
            }
        }
        return 1;
    }
    for (i = 0; i < a->dims && i < CC_MAX_DIMS; i++) {
        if (a->dim[i] != b->dim[i]) {
            return 0;
        }
    }
    if (a->kind == TK_STRUCT && a->sid != b->sid) {
        return 0;
    }
    return 1;
}

static int type_align(const Type *t)
{
    int a = 1;
    int i;

    if (t->dims > 0) {
        Type e = type_index(t);
        return type_align(&e);
    }
    if (t->kind == TK_DBL || t->kind == TK_LLONG) {
        return 8;
    }
    if (t->kind == TK_SHORT) {
        return 2;
    }
    if (t->kind == TK_FLOAT || t->kind == TK_BITINT) {
        return type_size(t) >= 4 ? 4 : type_size(t);
    }
    if (t->kind == TK_PTR || t->kind == TK_INT || t->kind == TK_FUNC) {
        return 4;
    }
    if (t->kind == TK_STRUCT && t->sid >= 0 && t->sid < nstructs) {
        return structs[t->sid].align > 0 ? structs[t->sid].align : 1;
    }
    return a;
}

static int find_field(int sid, const char *name)
{
    int i;

    if (sid < 0 || sid >= nstructs) {
        return -1;
    }
    for (i = 0; i < structs[sid].nfields; i++) {
        if (strcmp(structs[sid].fname[i], name) == 0) {
            return i;
        }
    }
    return -1;
}

static Type parse_ret_type(const char *name)
{
    Type t;
    int i;

    memset(&t, 0, sizeof(t));
    t.kind = TK_INT;
    for (i = 0; i < nfuncs; i++) {
        if (funcs[i].used && strcmp(funcs[i].name, name) == 0) {
            return funcs[i].ret_type;
        }
    }
    {
        int td;
        if (strcmp(name, "div") == 0) { td = find_typedef("div_t"); if (td >= 0) return typedefs[td].type; }
        if (strcmp(name, "ldiv") == 0) { td = find_typedef("ldiv_t"); if (td >= 0) return typedefs[td].type; }
        if (strcmp(name, "lldiv") == 0) { td = find_typedef("lldiv_t"); if (td >= 0) return typedefs[td].type; }
        if (strcmp(name, "localtime") == 0 || strcmp(name, "gmtime") == 0) {
            for (i = 0; i < nstructs; i++) {
                if (strcmp(structs[i].name, "tm") == 0) {
                    Type st; memset(&st, 0, sizeof(st));
                    st.kind = TK_STRUCT; st.sid = (short)i;
                    return type_ptr_to(&st);
                }
            }
        }
        if (strcmp(name, "strtoll") == 0 || strcmp(name, "strtoull") == 0 ||
            strcmp(name, "atoll") == 0 || strcmp(name, "llabs") == 0) {
            t.kind = TK_LLONG; t.uns = (strcmp(name, "strtoull") == 0); return t;
        }
        if (strcmp(name, "strtod") == 0 || strcmp(name, "atof") == 0 ||
            strcmp(name, "sqrt") == 0 || strcmp(name, "fabs") == 0 ||
            strcmp(name, "floor") == 0 || strcmp(name, "ceil") == 0 ||
            strcmp(name, "pow") == 0 || strcmp(name, "sin") == 0 ||
            strcmp(name, "cos") == 0 || strcmp(name, "exp") == 0 ||
            strcmp(name, "log") == 0 || strcmp(name, "tan") == 0 ||
            strcmp(name, "atan2") == 0 || strcmp(name, "round") == 0 ||
            strcmp(name, "fmod") == 0 || strcmp(name, "sinh") == 0 ||
            strcmp(name, "cosh") == 0 || strcmp(name, "tanh") == 0 ||
            strcmp(name, "asin") == 0 || strcmp(name, "acos") == 0 ||
            strcmp(name, "atan") == 0 || strcmp(name, "log10") == 0 ||
            strcmp(name, "log2") == 0 || strcmp(name, "exp2") == 0 ||
            strcmp(name, "trunc") == 0 || strcmp(name, "cbrt") == 0 ||
            strcmp(name, "hypot") == 0 || strcmp(name, "fmin") == 0 ||
            strcmp(name, "fmax") == 0 || strcmp(name, "fdim") == 0 ||
            strcmp(name, "ldexp") == 0 || strcmp(name, "scalbn") == 0 ||
            strcmp(name, "frexp") == 0 || strcmp(name, "modf") == 0 ||
            strcmp(name, "asinh") == 0 || strcmp(name, "acosh") == 0 ||
            strcmp(name, "atanh") == 0 || strcmp(name, "expm1") == 0 ||
            strcmp(name, "log1p") == 0 || strcmp(name, "copysign") == 0 ||
            strcmp(name, "logb") == 0 || strcmp(name, "remainder") == 0 ||
            strcmp(name, "nan") == 0 || strcmp(name, "strtof") == 0 ||
            strcmp(name, "strtold") == 0 || strcmp(name, "sqrtf") == 0 ||
            strcmp(name, "fabsf") == 0 || strcmp(name, "floorf") == 0 ||
            strcmp(name, "ceilf") == 0 || strcmp(name, "powf") == 0 ||
            strcmp(name, "expf") == 0 || strcmp(name, "logf") == 0 ||
            strcmp(name, "sinf") == 0 || strcmp(name, "cosf") == 0) {
            t.kind = TK_DBL; return t;
        }
        if (strcmp(name, "strcpy") == 0 || strcmp(name, "strncpy") == 0 ||
            strcmp(name, "strcat") == 0 || strcmp(name, "strncat") == 0 ||
            strcmp(name, "strchr") == 0 || strcmp(name, "strrchr") == 0 ||
            strcmp(name, "strstr") == 0 || strcmp(name, "strpbrk") == 0 ||
            strcmp(name, "strtok") == 0 || strcmp(name, "strdup") == 0 ||
            strcmp(name, "strerror") == 0 || strcmp(name, "getenv") == 0 ||
            strcmp(name, "memcpy") == 0 || strcmp(name, "memmove") == 0 ||
            strcmp(name, "memset") == 0 || strcmp(name, "memchr") == 0 ||
            strcmp(name, "fgets") == 0 || strcmp(name, "malloc") == 0 ||
            strcmp(name, "calloc") == 0 || strcmp(name, "realloc") == 0 ||
            strcmp(name, "setlocale") == 0 || strcmp(name, "asctime") == 0 ||
            strcmp(name, "ctime") == 0 || strcmp(name, "strtok_r") == 0 ||
            strcmp(name, "stpcpy") == 0 || strcmp(name, "stpncpy") == 0 ||
            strcmp(name, "memccpy") == 0 || strcmp(name, "memset_explicit") == 0 ||
            strcmp(name, "strndup") == 0 || strcmp(name, "aligned_alloc") == 0 ||
            strcmp(name, "strerror") == 0) {
            t.kind = TK_PTR; t.star = 1; t.pkind = TK_CHAR; return t;
        }
    }
    return t;
}

#define CC_MAX_CALLNAMES 1536
static char call_name_table[CC_MAX_CALLNAMES][CC_NAME_LEN];
static int ncall_names;

static int parse_call(const char *name)
{
    int id = node_new(ND_CALL);
    int head = 0;
    int *tail = &head;
    int nargs = 0;

    if (strlen(name) >= CC_NAME_LEN) {
        cc_fail("call name too long");
        return 0;
    }
    if (ncall_names >= CC_MAX_CALLNAMES) {
        cc_fail("too many calls");
        return 0;
    }
    strcpy(call_name_table[ncall_names], name);
    nodes[id].a = ncall_names;
    ncall_names++;
    node_type[id] = parse_ret_type(name);

    lex_next(&lex); /* '(' */
    while (!tok_is(")") && !cc_err) {
        int arg = parse_assign();

        *tail = node_new(ND_ARGS);
        nodes[*tail].a = arg;
        tail = &nodes[*tail].b;
        nargs++;
        if (tok_is(",")) {
            lex_next(&lex);
        } else {
            break;
        }
    }
    tok_expect(")");
    nodes[id].b = head;
    nodes[id].c = nargs;
    return id;
}

static int parse_callptr(const char *name, int slot, int is_global)
{
    int id = node_new(ND_CALLPTR);
    int head = 0;
    int *tail = &head;
    int nargs = 0;

    (void)name;
    nodes[id].a = slot;
    nodes[id].aux = (int16_t)is_global;
    lex_next(&lex); /* '(' */
    while (!tok_is(")") && !cc_err) {
        int arg = parse_assign();
        int anode = node_new(ND_ARGS);

        nodes[anode].a = arg;
        *tail = anode;
        tail = &nodes[anode].b;
        nargs++;
        if (tok_is(",")) {
            lex_next(&lex);
            continue;
        }
        break;
    }
    tok_expect(")");
    nodes[id].b = head;
    nodes[id].c = nargs;
    node_type[id].kind = TK_INT;
    return id;
}

static int parse_generic_expr(void)
{
    int ctl;
    int selected = 0;
    int defexpr = 0;
    Type ct;

    lex_next(&lex);                /* _Generic */
    tok_expect("(");
    ctl = parse_assign();
    if (cc_err) {
        return 0;
    }
    ct = node_type[ctl];
    if (ct.dims > 0) {
        ct = type_decay(&ct);
    }
    tok_expect(",");
    while (!tok_is(")") && !cc_err) {
        int isdef = 0;
        int ex;
        Type at;

        if (tok_is("default")) {
            isdef = 1;
            lex_next(&lex);
        } else {
            if (!parse_type(&at)) {
                cc_fail("type expected in _Generic");
                return 0;
            }
        }
        tok_expect(":");
        ex = parse_assign();
        if (isdef) {
            defexpr = ex;
        } else if (selected == 0 && type_same(&ct, &at)) {
            selected = ex;
        }
        if (tok_is(",")) {
            lex_next(&lex);
            continue;
        }
        break;
    }
    tok_expect(")");
    if (selected == 0) {
        selected = defexpr;
    }
    if (selected == 0) {
        cc_fail("no matching _Generic association");
        return 0;
    }
    return selected;
}

static int parse_primary(void)
{
    if (tok_is("_Generic")) {
        return parse_generic_expr();
    }
    if (tok_is("true") || tok_is("false")) {
        int id = node_new(ND_NUM);
        int v = tok_is("true") ? 1 : 0;

        lex_next(&lex);
        nodes[id].a = v;
        node_type[id].kind = TK_CHAR;
        node_type[id].uns = 1;
        return id;
    }
    if (tok_is("nullptr")) {
        int id = node_new(ND_NUM);

        lex_next(&lex);
        nodes[id].a = 0;
        nodes[id].aux = 3;
        node_type[id].kind = TK_PTR;
        node_type[id].star = 1;
        node_type[id].pkind = TK_VOID;
        return id;
    }
    if (lex.current.type == TK_NUM) {
        int id = node_new(ND_NUM);
        int is_float = lex.current.is_float;
        int ik = lex.current.int_kind;

        if (lex.current.char_kind) {
            nodes[id].a = lex.current.num;
            nodes[id].aux = 0;
            if (lex.current.char_kind == 1) {
                node_type[id].kind = TK_CHAR;
                node_type[id].uns = 1;
            } else if (lex.current.char_kind == 2) {
                node_type[id].kind = TK_SHORT;
                node_type[id].uns = 1;
            } else if (lex.current.char_kind == 3) {
                node_type[id].kind = TK_INT;
                node_type[id].uns = 1;
            } else {
                node_type[id].kind = TK_INT;
                node_type[id].uns = 0;
            }
            lex_next(&lex);
            return id;
        }
        if (is_float) {
            node_dbl[id] = lex.current.dval;
            nodes[id].aux = 1;
            node_type[id].kind = (lex.current.flt_kind == 1) ? TK_FLOAT : TK_DBL;
            node_type[id].uns = 0;
        } else if (ik == 2 || ik == 3) {
            node_i64[id] = lex.current.lval;
            nodes[id].aux = (ik == 3) ? 5 : 4;
            node_type[id].kind = TK_LLONG;
            node_type[id].uns = (signed char)(ik == 3);
        } else {
            nodes[id].a = lex.current.num;
            nodes[id].aux = (ik == 1) ? 2 : 0;
            node_type[id].kind = TK_INT;
            node_type[id].uns = (signed char)(ik == 1);
        }
        lex_next(&lex);
        return id;
    }
    if (lex.current.type == TK_STR) {
        int id = node_new(ND_STR);
        int kind = lex.current.str_kind;
        int len = 0;

        nodes[id].a = lex.current.str_index;
        kind = string_kinds[lex.current.str_index];
        len = (int)strlen(strings[lex.current.str_index]);
        if (kind == 2) {
            /* count code points */
            const unsigned char *q = (const unsigned char *)strings[lex.current.str_index];
            int nc = 0;
            while (*q) { if ((*q & 0xC0) != 0x80) nc++; q++; }
            len = nc;
            node_type[id].kind = TK_SHORT;
            node_type[id].uns = 1;
        } else if (kind == 3) {
            const unsigned char *q = (const unsigned char *)strings[lex.current.str_index];
            int nc = 0;
            while (*q) { if ((*q & 0xC0) != 0x80) nc++; q++; }
            len = nc;
            node_type[id].kind = TK_INT;
            node_type[id].uns = 1;
        } else if (kind == 4) {
            const unsigned char *q = (const unsigned char *)strings[lex.current.str_index];
            int nc = 0;
            while (*q) { if ((*q & 0xC0) != 0x80) nc++; q++; }
            len = nc;
            node_type[id].kind = TK_INT;
            node_type[id].uns = 0;
        } else {
            node_type[id].kind = TK_CHAR;
            node_type[id].uns = (signed char)(kind == 1 ? 1 : 0);
        }
        node_type[id].dims = 1;
        node_type[id].dim[0] = (short)(len + 1);
        lex_next(&lex);
        return id;
    }
    if (tok_is_id()) {
        char name[CC_NAME_LEN];

        strcpy(name, lex.current.text);
        lex_next(&lex);
        if ((strcmp(name, "__func__") == 0 || strcmp(name, "__FUNCTION__") == 0) &&
            parsing != 0) {
            int si = cc_intern_string(parsing->name);
            int id = node_new(ND_STR);
            nodes[id].a = si;
            node_type[id].kind = TK_CHAR;
            node_type[id].dims = 1;
            node_type[id].dim[0] = (short)(strlen(parsing->name) + 1);
            return id;
        }
        if (tok_is("(")) {
            int is_global = 1;
            int slot = lookup_symbol(name, &is_global);

            if (slot >= 0) {
                Type *tt = sym_type(slot, is_global);

                if (tt->kind == TK_PTR && tt->pkind == TK_FUNC) {
                    return parse_callptr(name, slot, is_global);
                }
            }
            return parse_call(name);
        }
        {
            int ei = find_enum(name);

            if (ei >= 0) {
                int id = node_new(ND_NUM);

                nodes[id].a = enum_consts[ei].value;
                node_type[id].kind = TK_INT;
                return id;
            }
        }
        {
            int ci = find_const(name);

            if (ci >= 0) {
                int id = node_new(ND_NUM);
                Num cv = const_vals[ci];
                if (cv.kind == NUM_DBL) {
                    node_dbl[id] = cv.d;
                    nodes[id].aux = 1;
                } else if (cv.kind == NUM_INT && cv.ll) {
                    node_i64[id] = cv.i;
                    nodes[id].aux = cv.uns ? 5 : 4;
                } else {
                    nodes[id].a = num_to_int(cv);
                    nodes[id].aux = cv.uns ? 2 : 0;
                }
                node_type[id] = const_types[ci];
                return id;
            }
        }
        /* A bare function name used as a value is a function pointer.
           Check this before lookup_symbol(), which implicitly creates a
           global slot for an unknown name. */
        {
            int fi = resolve_function(name);

            if (fi >= 0) {
                int id = node_new(ND_FUNCPTR);

                nodes[id].a = fi;
                node_type[id].kind = TK_PTR;
                node_type[id].star = 1;
                node_type[id].pkind = TK_FUNC;
                return id;
            }
        }
        {
            int is_global = 1;
            int slot = lookup_symbol(name, &is_global);
            int id = node_new(ND_VAR);

            nodes[id].a = slot;
            nodes[id].b = is_global;
            node_type[id] = *sym_type(slot, is_global);
            return id;
        }
    }
    if (tok_is("(")) {
        int e;

        lex_next(&lex);
        e = parse_expr();
        tok_expect(")");
        return e;
    }
    cc_fail("expression expected");
    return 0;
}

static int parse_postfix(void)
{
    int e = parse_primary();

    /* a[i] binds tighter than ++/-- and has to be resolved before them. */
    for (;;) {
        if (tok_is("[")) {
            int idx;
            int id;
            Type bt;

            lex_next(&lex);
            idx = parse_expr();
            tok_expect("]");
            id = node_new(ND_INDEX);
            nodes[id].a = e;
            nodes[id].b = idx;
            bt = node_type[e];
            node_type[id] = (bt.dims > 0) ? type_index(&bt) : type_deref(&bt);
            e = id;
            continue;
        }
        if (tok_is(".") || tok_is("->")) {
            int arrow = tok_is("->");
            char fname[CC_NAME_LEN];
            int id;
            int sid;
            int fi;
            Type bt;

            lex_next(&lex);
            tok_expect_id(fname);
            if (cc_err) {
                return e;
            }
            bt = node_type[e];
            if (arrow) {
                int d = node_new(ND_DEREF);

                nodes[d].a = e;
                node_type[d] = type_deref(&bt);
                e = d;
                bt = node_type[e];
            }
            if (bt.kind != TK_STRUCT) {
                cc_fail("member access on something that is not a struct");
                return e;
            }
            sid = bt.sid;
            fi = find_field(sid, fname);
            if (fi < 0) {
                cc_fail("no such struct member");
                return e;
            }
            id = node_new(ND_MEMBER);
            nodes[id].a = e;
            nodes[id].b = sid;
            nodes[id].c = fi;
            node_type[id] = structs[sid].ftype[fi];
            e = id;
            continue;
        }
        if (tok_is("(")) {
            /* Call through an arbitrary expression (e.g. fps[i](...)). */
            int id = node_new(ND_CALLPTR_EXPR);
            int head = 0;
            int *tail = &head;
            int nargs = 0;

            nodes[id].a = e;
            lex_next(&lex); /* '(' */
            while (!tok_is(")") && !cc_err) {
                int arg = parse_assign();
                int anode = node_new(ND_ARGS);

                nodes[anode].a = arg;
                *tail = anode;
                tail = &nodes[anode].b;
                nargs++;
                if (tok_is(",")) {
                    lex_next(&lex);
                    continue;
                }
                break;
            }
            tok_expect(")");
            nodes[id].b = head;
            nodes[id].c = nargs;
            node_type[id].kind = TK_INT;
            e = id;
            continue;
        }
        break;
    }

    while (tok_is("++") || tok_is("--")) {
        int id = node_new(ND_POST);

        nodes[id].a = e;
        nodes[id].aux = (tok_is("++") ? 1 : 2);
        lex_next(&lex);
        e = id;
    }
    return e;
}

static void parse_abstract_array_dims(Type *t)
{
    while (tok_is("[")) {
        int n = 0;

        lex_next(&lex);
        if (!tok_is("]")) {
            int e = parse_assign();
            if (e > 0 && nodes[e].op == ND_NUM && nodes[e].aux == 0) {
                n = (int)nodes[e].a;
            }
        }
        tok_expect("]");
        if (t->dims < CC_MAX_DIMS) {
            t->dim[t->dims++] = (short)n;
        }
    }
}

static int init_list_count(int list)
{
    int n = 0;
    int max = 0;

    while (list != 0) {
        if (nodes[list].b > 0) {
            n = (int)nodes[list].b - 1;
            if (n > max) max = n;
        }
        n++;
        if (n > max) max = n;
        list = (int)nodes[list].d;
    }
    return max;
}

static void complit_prepare(int node)
{
    Type t = node_type[node];
    int addr = (int)nodes[node].b;

    if (addr == 0) {
        int size = type_size(&t);
        if (size <= 0) size = 1;
        if (static_used + size > CC_STATIC_LIMIT) {
            cc_fail("out of static memory");
            return;
        }
        addr = static_used;
        static_used += size;
        memset(cc_mem + addr, 0, size);
        nodes[node].b = addr;
    }
    memset(cc_mem + addr, 0, type_size(&t) > 0 ? type_size(&t) : 1);
    {
        int init = (int)nodes[node].a;
        if (init > 0 && nodes[init].op == ND_INITLIST) {
            if (t.dims > 0) {
                int k = 0;
                int total = 1;
                for (int d = 0; d < t.dims; d++) total *= t.dim[d];
                init_fill(addr, &t, init, &k, total);
            } else if (t.kind == TK_STRUCT) {
                init_struct(addr, t.sid, init);
            } else {
                int item = (int)nodes[init].a;
                if (item > 0) {
                    Type st = t;
                    Num v = eval(item);
                    st.dims = 0;
                    mem_store(addr, &st, v);
                }
            }
        } else if (init > 0) {
            Num v = eval(init);
            Type st = t;
            st.dims = 0;
            if (!cc_err) mem_store(addr, &st, v);
        }
    }
}

static int parse_unary(void)
{
    if (tok_is("alignof") || tok_is("_Alignof")) {
        int id;
        Type at;

        lex_next(&lex);
        tok_expect("(");
        if (is_type_start()) {
            if (!parse_type(&at)) {
                cc_fail("bad alignof");
                return 0;
            }
            parse_abstract_array_dims(&at);
        } else {
            int e = parse_unary();
            at = node_type[e];
        }
        tok_expect(")");
        id = node_new(ND_NUM);
        nodes[id].a = type_align(&at);
        node_type[id].kind = TK_INT;
        return id;
    }
    if (tok_is("sizeof")) {
        int id;
        int paren = 0;

        lex_next(&lex);
        if (tok_is("(")) {
            paren = 1;
            lex_next(&lex);
        }
        if (is_type_start()) {
            Type t;

            if (!parse_type(&t)) {
                cc_fail("bad sizeof");
                return 0;
            }
            parse_abstract_array_dims(&t);
            if (paren && !cc_err) {
                tok_expect(")");
            }
            id = node_new(ND_NUM);
            nodes[id].a = type_size(&t);
            return id;
        }
        {
            int e = parse_unary();
            Type t = node_type[e];

            if (paren && !cc_err) {
                tok_expect(")");
            }
            id = node_new(ND_NUM);
            nodes[id].a = type_size(&t);
            if (nodes[id].a <= 0) {
                nodes[id].a = 1;
            }
            return id;
        }
    }
    if (tok_is("(")) {
        Lexer save = lex;
        Type ct;

        lex_next(&lex);
        if (is_type_start() && parse_type(&ct)) {
            int id;
            int e;

            parse_abstract_array_dims(&ct);
            if (cc_err) {
                return 0;
            }
            tok_expect(")");
            if (tok_is("{")) {
                /* C99 compound literal: (type){ initializer } */
                id = node_new(ND_COMPLIT);
                if (ct.dims > 0 && ct.dim[ct.dims - 1] == 0) {
                    Lexer cm = lex;
                    int tmp = parse_init_list(&ct);
                    if (!cc_err) {
                        int cnt = init_list_count(tmp);
                        if (ct.dim[ct.dims - 1] == 0) {
                            ct.dim[ct.dims - 1] = (short)cnt;
                        }
                        node_type[id] = ct;
                        nodes[id].a = tmp;
                        return id;
                    }
                    lex = cm;
                    cc_err = 0;
                }
                nodes[id].a = parse_init_list(&ct);
                node_type[id] = ct;
                return id;
            }
            e = parse_unary();
            id = node_new(ND_CAST);
            nodes[id].a = e;
            node_type[id] = ct;
            return id;
        }
        lex = save;
    }
    if (tok_is("&")) {
        int id;
        int e;

        lex_next(&lex);
        e = parse_unary();
        if (e > 0 && nodes[e].op == ND_FUNCPTR) {
            /* &function is the same function designator/pointer */
            return e;
        }
        id = node_new(ND_ADDR);
        nodes[id].b = e;
        node_type[id] = type_ptr_to(&node_type[e]);
        return id;
    }
    if (tok_is("*")) {
        int id;
        Type bt;

        lex_next(&lex);
        id = node_new(ND_DEREF);
        nodes[id].a = parse_unary();
        bt = node_type[nodes[id].a];
        node_type[id] = type_deref(&bt);
        return id;
    }
    if (tok_is("-") || tok_is("!") || tok_is("~") || tok_is("+")) {
        char op = lex.current.text[0];
        int id;

        lex_next(&lex);
        id = node_new(ND_UN);
        nodes[id].a = op;
        nodes[id].b = parse_unary();
        return id;
    }
    if (tok_is("++") || tok_is("--")) {
        int pre = (lex.current.text[0] == '+') ? 1 : 2;
        int id;

        lex_next(&lex);
        id = node_new(ND_UN);
        nodes[id].a = pre;
        nodes[id].b = parse_unary();
        return id;
    }
    return parse_postfix();
}

static int parse_mul(void)
{
    int e = parse_unary();

    while (tok_is("*") || tok_is("/") || tok_is("%")) {
        char op = lex.current.text[0];
        int id;

        lex_next(&lex);
        id = node_new(ND_BIN);
        nodes[id].a = op;
        nodes[id].b = e;
        nodes[id].c = parse_unary();
        e = id;
    }
    return e;
}

static int parse_add(void)
{
    int e = parse_mul();

    while (tok_is("+") || tok_is("-")) {
        char op = lex.current.text[0];
        int id;

        lex_next(&lex);
        id = node_new(ND_BIN);
        nodes[id].a = op;
        nodes[id].b = e;
        nodes[id].c = parse_mul();
        {
            Type lt = node_type[nodes[id].b];
            Type rt = node_type[nodes[id].c];

            /* Array operands decay to pointers in arithmetic: m + 2 == &m[2].
             * Without this the result kept the array type and ptr_step() read
             * an uninitialised pkind (int, stride 4) for a char array. */
            lt = type_decay(&lt);
            rt = type_decay(&rt);
            node_type[id] = (lt.kind == TK_PTR) ? lt
                          : (rt.kind == TK_PTR) ? rt : lt;
        }
        e = id;
    }
    return e;
}

static int parse_shift(void)
{
    int e = parse_add();

    while (tok_is("<<") || tok_is(">>")) {
        char op = (lex.current.text[0] == '<') ? 'L' : 'R';
        int id;

        lex_next(&lex);
        id = node_new(ND_BIN);
        nodes[id].a = op;
        nodes[id].b = e;
        nodes[id].c = parse_add();
        e = id;
    }
    return e;
}

static int parse_rel(void)
{
    int e = parse_shift();

    while (tok_is("<") || tok_is("<=") || tok_is(">") || tok_is(">=")) {
        int code;

        if (tok_is("<")) {
            code = 1;
        } else if (tok_is("<=")) {
            code = 2;
        } else if (tok_is(">")) {
            code = 3;
        } else {
            code = 4;
        }
        lex_next(&lex);
        {
            int id = node_new(ND_BIN);

            nodes[id].a = (char)(0x60 + code);
            nodes[id].b = e;
            nodes[id].c = parse_shift();
            e = id;
        }
    }
    return e;
}

static int parse_eq(void)
{
    int e = parse_rel();

    while (tok_is("==") || tok_is("!=")) {
        int code = tok_is("==") ? 5 : 6;
        int id;

        lex_next(&lex);
        id = node_new(ND_BIN);
        nodes[id].a = (char)(0x60 + code);
        nodes[id].b = e;
        nodes[id].c = parse_rel();
        e = id;
    }
    return e;
}

static int parse_bitand(void)
{
    int e = parse_eq();

    while (tok_is("&")) {
        int id;

        lex_next(&lex);
        id = node_new(ND_BIN);
        nodes[id].a = '&';
        nodes[id].b = e;
        nodes[id].c = parse_eq();
        e = id;
    }
    return e;
}

static int parse_bitxor(void)
{
    int e = parse_bitand();

    while (tok_is("^")) {
        int id;

        lex_next(&lex);
        id = node_new(ND_BIN);
        nodes[id].a = '^';
        nodes[id].b = e;
        nodes[id].c = parse_bitand();
        e = id;
    }
    return e;
}

static int parse_bitor(void)
{
    int e = parse_bitxor();

    while (tok_is("|")) {
        int id;

        lex_next(&lex);
        id = node_new(ND_BIN);
        nodes[id].a = '|';
        nodes[id].b = e;
        nodes[id].c = parse_bitxor();
        e = id;
    }
    return e;
}

static int parse_land(void)
{
    int e = parse_bitor();

    while (tok_is("&&")) {
        int id;

        lex_next(&lex);
        id = node_new(ND_BIN);
        nodes[id].a = 'A';
        nodes[id].b = e;
        nodes[id].c = parse_bitor();
        e = id;
    }
    return e;
}

static int parse_lor(void)
{
    int e = parse_land();

    while (tok_is("||")) {
        int id;

        lex_next(&lex);
        id = node_new(ND_BIN);
        nodes[id].a = 'O';
        nodes[id].b = e;
        nodes[id].c = parse_land();
        e = id;
    }
    return e;
}

static int parse_cond(void)
{
    int c = parse_lor();

    if (tok_is("?")) {
        int id = node_new(ND_COND);

        lex_next(&lex);
        nodes[id].a = c;
        nodes[id].b = parse_expr();
        tok_expect(":");
        nodes[id].c = parse_cond();
        return id;
    }
    return c;
}

static int parse_assign(void)
{
    int e = parse_cond();

    if (tok_is("=") || tok_is("+=") || tok_is("-=") || tok_is("*=") ||
        tok_is("/=") || tok_is("%=") || tok_is("&=") || tok_is("|=") ||
        tok_is("^=") || tok_is("<<=") || tok_is(">>=")) {
        char code = '=';

        if (lex.current.text[0] == '+') {
            code = '+';
        } else if (lex.current.text[0] == '-') {
            code = '-';
        } else if (lex.current.text[0] == '*') {
            code = '*';
        } else if (lex.current.text[0] == '/') {
            code = '/';
        } else if (lex.current.text[0] == '%') {
            code = '%';
        } else if (lex.current.text[0] == '&') {
            code = '&';
        } else if (lex.current.text[0] == '|') {
            code = '|';
        } else if (lex.current.text[0] == '^') {
            code = '^';
        } else if (lex.current.text[0] == '<') {
            code = 'L';
        } else if (lex.current.text[0] == '>') {
            code = 'R';
        }
        lex_next(&lex);
        {
            int id = node_new(ND_ASSIGN);

            nodes[id].a = e;
            nodes[id].aux = (int16_t)code;
            nodes[id].b = parse_assign();
            return id;
        }
    }
    return e;
}

static int parse_expr(void)
{
    int e = parse_assign();

    while (tok_is(",")) {
        int id;

        lex_next(&lex);
        id = node_new(ND_BIN);
        nodes[id].a = ',';
        nodes[id].b = e;
        nodes[id].c = parse_assign();
        node_type[id] = node_type[nodes[id].c];
        e = id;
    }
    return e;
}

static int parse_block(void);

static int is_type_qualifier_word(void)
{
    return tok_is("const") || tok_is("volatile") || tok_is("restrict") ||
           tok_is("static") || tok_is("extern") || tok_is("auto") ||
           tok_is("register") || tok_is("inline") || tok_is("constexpr") ||
           tok_is("_Noreturn") || tok_is("thread_local") ||
           tok_is("_Thread_local");
}

static int is_type_start(void)
{
    if (tok_is("int") || tok_is("char") || tok_is("short") ||
        tok_is("long") || tok_is("double") || tok_is("float") ||
        tok_is("void") || tok_is("struct") || tok_is("union") ||
        tok_is("enum") || tok_is("unsigned") || tok_is("signed") ||
        tok_is("_Bool") || tok_is("bool") || tok_is("typeof") ||
        tok_is("typeof_unqual") || tok_is("alignas") ||
        tok_is("_Alignas") || tok_is("_BitInt") || tok_is("_Atomic") ||
        tok_is("_Complex") || tok_is("_Imaginary") ||
        tok_is("_Decimal32") || tok_is("_Decimal64") ||
        tok_is("_Decimal128") || tok_is("_Float16") || tok_is("_Float32") ||
        tok_is("_Float64") || tok_is("_Float128") || tok_is("__fp16") ||
        tok_is("__float128") || is_type_qualifier_word()) {
        return 1;
    }
    if (tok_is_id() && find_typedef(lex.current.text) >= 0) {
        return 1;
    }
    return 0;
}

static int find_struct(const char *name)
{
    int i;

    for (i = 0; i < nstructs; i++) {
        if (strcmp(structs[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

/* C23 attributes: [[nodiscard]], [[deprecated("...")]], etc.  The
   interpreter accepts the syntax and ignores the semantic hint. */
static void skip_attributes(void)
{
    while (tok_is("[")) {
        Lexer save = lex;

        lex_next(&lex);
        if (!tok_is("[")) {
            lex = save;
            return;
        }
        lex_next(&lex);
        while (!cc_err && lex.current.type != TK_EOF) {
            if (tok_is("]")) {
                lex_next(&lex);
                if (tok_is("]")) {
                    lex_next(&lex);
                    break;
                }
                continue;
            }
            lex_next(&lex);
        }
    }
}

static int parse_struct_specifier(Type *out, int is_union);
static int parse_enum_def(void);
static int parse_declarator(Type base, char *name, Type *out,
                            int dim_nodes[CC_MAX_DIMS], int *ndims,
                            int *is_func);
static int parse_assign(void);

/* Parse declaration specifiers: qualifiers/storage classes, signed/unsigned,
   short/long, char/_Bool/bool/float/double/void, struct/union/enum,
   typedef names, typeof, _BitInt(N), _Atomic(T), or C23 auto.
   Pointer stars are handled by parse_type_pointers()/declarators. */
static int parse_type_mode(Type *t, int allow_star)
{
    int uns = 0;
    int saw = 0;
    int is_char = 0;
    int is_short = 0;
    int is_double = 0;
    int is_float = 0;
    int is_void = 0;
    int is_bool = 0;
    int is_ll = 0;
    int is_bitint = 0;
    int bitwidth = 0;
    int is_auto = 0;
    int long_count = 0;
    int from_typedef = 0;
    int is_aggregate = 0;

    memset(t, 0, sizeof(*t));
    for (;;) {
        skip_attributes();
        if (tok_is("auto")) {
            /* C23 auto type specifier; old-style "auto int x" is tolerated */
            is_auto = 1;
            lex_next(&lex);
            continue;
        }
        if (is_type_qualifier_word()) {
            lex_next(&lex);
            continue;
        }
        if (tok_is("alignas") || tok_is("_Alignas")) {
            lex_next(&lex);
            if (tok_is("(")) {
                lex_next(&lex);
                if (is_type_start()) {
                    Type atmp;
                    if (!parse_type(&atmp)) {
                        return 0;
                    }
                } else {
                    parse_assign();
                }
                tok_expect(")");
            }
            continue;
        }
        if (tok_is("_Atomic")) {
            lex_next(&lex);
            if (tok_is("(")) {
                Type at;
                lex_next(&lex);
                if (!parse_type(&at)) {
                    return 0;
                }
                tok_expect(")");
                *t = at;
                from_typedef = 1;
                saw = 1;
                break;
            }
            continue;
        }
        if (tok_is("_Complex") || tok_is("_Imaginary")) {
            /* accepted: complex values are represented by their real part */
            lex_next(&lex);
            saw = 1;
            is_double = 1;
            continue;
        }
        if (tok_is("_Decimal32")) {
            lex_next(&lex); saw = 1; is_float = 1; continue;
        }
        if (tok_is("_Decimal64") || tok_is("_Decimal128")) {
            lex_next(&lex); saw = 1; is_double = 1; continue;
        }
        if (tok_is("unsigned")) {
            uns = 1; saw = 1; lex_next(&lex); continue;
        }
        if (tok_is("signed")) {
            uns = 0; saw = 1; lex_next(&lex); continue;
        }
        if (tok_is("short")) {
            is_short = 1; saw = 1; lex_next(&lex); continue;
        }
        if (tok_is("long")) {
            long_count++;
            if (long_count >= 2) {
                is_ll = 1;
            }
            saw = 1;
            lex_next(&lex);
            continue;
        }
        if (tok_is("int")) {
            saw = 1; lex_next(&lex); continue;
        }
        if (tok_is("char")) {
            if (is_char || is_double || is_float || is_void || is_short ||
                is_ll || is_bitint) {
                return 0;
            }
            is_char = 1;
            saw = 1;
            lex_next(&lex);
            continue;
        }
        if (tok_is("_Bool") || tok_is("bool")) {
            if (is_char || is_double || is_float || is_void || is_short ||
                is_ll || is_bitint) {
                return 0;
            }
            is_char = 1;
            is_bool = 1;
            uns = 1;
            saw = 1;
            lex_next(&lex);
            continue;
        }
        if (tok_is("float") || tok_is("_Float16") || tok_is("_Float32") ||
            tok_is("__fp16") || tok_is("double") || tok_is("_Float64") ||
            tok_is("_Float128") || tok_is("__float128")) {
            int is_fl = tok_is("float") || tok_is("_Float16") ||
                        tok_is("_Float32") || tok_is("__fp16");
            if (is_char || is_double || is_float || is_void || is_short ||
                is_ll || is_bitint) {
                return 0;
            }
            if (is_fl) {
                is_float = 1;
            } else {
                is_double = 1;
            }
            saw = 1;
            lex_next(&lex);
            continue;
        }
        if (tok_is("void")) {
            if (is_char || is_double || is_float || is_void || is_short ||
                is_ll || is_bitint) {
                return 0;
            }
            is_void = 1;
            saw = 1;
            lex_next(&lex);
            continue;
        }
        if (tok_is("_BitInt")) {
            int e;

            if (saw) {
                return 0;
            }
            lex_next(&lex);
            tok_expect("(");
            if (cc_err) {
                return 0;
            }
            e = parse_assign();
            if (cc_err || e <= 0) {
                return 0;
            }
            bitwidth = num_to_int(eval(e));
            tok_expect(")");
            if (bitwidth < 1 || bitwidth > 64) {
                cc_fail("_BitInt width must be 1..64 in MiniOS cc");
                return 0;
            }
            is_bitint = 1;
            is_ll = 1;
            saw = 1;
            continue;
        }
        if (tok_is("struct") || tok_is("union")) {
            if (is_char || is_double || is_float || is_void || is_short ||
                is_ll || is_bitint) {
                return 0;
            }
            if (!parse_struct_specifier(t, tok_is("union"))) {
                return 0;
            }
            is_aggregate = 1;
            saw = 1;
            from_typedef = 1;
            break;
        }
        if (tok_is("typeof") || tok_is("typeof_unqual")) {
            Type nt;

            if (saw) {
                return 0;
            }
            lex_next(&lex);
            tok_expect("(");
            if (is_type_start()) {
                if (!parse_type(&nt)) {
                    return 0;
                }
            } else {
                int e = parse_assign();
                if (cc_err) {
                    return 0;
                }
                nt = node_type[e];
            }
            tok_expect(")");
            *t = nt;
            from_typedef = 1;
            saw = 1;
            break;
        }
        if (tok_is("enum")) {
            if (is_char || is_double || is_float || is_void || is_short ||
                is_ll || is_bitint) {
                return 0;
            }
            if (enum_def_ahead()) {
                Type et;
                memset(&et, 0, sizeof(et));
                et.kind = TK_INT;
                et.uns = (signed char)uns;
                parse_enum_def();
                *t = et;
            } else {
                lex_next(&lex);
                if (tok_is_id()) {
                    lex_next(&lex);
                }
                t->kind = TK_INT;
                t->uns = (signed char)uns;
                saw = 1;
                from_typedef = 1;
                break;
            }
            is_aggregate = 1;
            saw = 1;
            from_typedef = 1;
            break;
        }
        if (!saw && tok_is_id()) {
            char nm[CC_NAME_LEN];
            int td;

            strcpy(nm, lex.current.text);
            td = find_typedef(nm);
            if (td < 0) {
                break;
            }
            lex_next(&lex);
            *t = typedefs[td].type;
            if (uns) {
                t->uns = 1;
            }
            from_typedef = 1;
            saw = 1;
            break;
        }
        break;
    }
    if (!saw && is_auto) {
        t->kind = TK_AUTO;
        from_typedef = 1;
        saw = 1;
    }
    if (!saw) {
        return 0;
    }
    if (!from_typedef && !is_aggregate) {
        if (is_bitint) {
            t->kind = TK_BITINT;
            t->sid = (short)bitwidth;
            t->uns = (signed char)uns;
        } else if (is_short) {
            t->kind = TK_SHORT;
            t->uns = (signed char)uns;
        } else if (is_char) {
            t->kind = TK_CHAR;
            t->uns = (signed char)(is_bool ? 1 : uns);
            t->is_bool = (signed char)is_bool;
        } else if (is_float && long_count == 0 && !is_double) {
            t->kind = TK_FLOAT;
        } else if (is_double || is_float) {
            t->kind = TK_DBL;
        } else if (is_void) {
            t->kind = TK_VOID;
        } else if (is_ll) {
            t->kind = TK_LLONG;
            t->uns = (signed char)uns;
        } else {
            t->kind = TK_INT;
            t->uns = (signed char)uns;
        }
    }
    while (is_type_qualifier_word()) {
        lex_next(&lex);
    }
    if (allow_star) {
        while (tok_is("*")) {
            *t = type_ptr_to(t);
            lex_next(&lex);
            while (is_type_qualifier_word()) {
                lex_next(&lex);
            }
            skip_attributes();
        }
    }
    return 1;
}

static int parse_type(Type *t)
{
    return parse_type_mode(t, 1);
}

/* A declarator is built from operations from the identifier outward:
   pointer, array(N), function.  Applying them in reverse order to the
   base type follows C's "declaration follows use" rule. */
#define DECL_OP_PTR   1
#define DECL_OP_ARRAY 2
#define DECL_OP_FUNC  3
#define DECL_MAX_OPS  24

typedef struct {
    signed char kind;
    int dim_node;
    int dim_val;
} DeclOp;

static void type_prepend_dim(Type *t, int n)
{
    int i;

    if (t->dims >= CC_MAX_DIMS) {
        return;
    }
    for (i = CC_MAX_DIMS - 1; i > 0; i--) {
        t->dim[i] = t->dim[i - 1];
    }
    t->dim[0] = (short)n;
    t->dims++;
}

static int decl_inner(char *name, int *has_name, DeclOp *ops, int *nops)
{
    int stars = 0;
    int i;

    skip_attributes();
    while (tok_is("*")) {
        stars++;
        lex_next(&lex);
        while (is_type_qualifier_word()) {
            lex_next(&lex);
        }
        skip_attributes();
    }
    if (tok_is("(")) {
        lex_next(&lex);
        if (!decl_inner(name, has_name, ops, nops)) {
            return 0;
        }
        tok_expect(")");
        if (cc_err) {
            return 0;
        }
    } else if (tok_is_id()) {
        if (!*has_name) {
            strncpy(name, lex.current.text, CC_NAME_LEN - 1);
            name[CC_NAME_LEN - 1] = 0;
            *has_name = 1;
        }
        lex_next(&lex);
    } else {
        /* abstract declarator: no identifier here */
    }
    skip_attributes();
    while (tok_is("[")) {
        int e = 0;
        int n = 0;

        lex_next(&lex);
        if (!tok_is("]")) {
            if (tok_is("static") || tok_is("const") || tok_is("volatile") ||
                tok_is("restrict")) {
                lex_next(&lex);
            }
            e = parse_assign();
            if (e > 0 && nodes[e].op == ND_NUM && nodes[e].aux == 0) {
                n = (int)nodes[e].a;
            }
        }
        tok_expect("]");
        if (cc_err) {
            return 0;
        }
        if (*nops < DECL_MAX_OPS) {
            ops[*nops].kind = DECL_OP_ARRAY;
            ops[*nops].dim_node = e;
            ops[*nops].dim_val = n;
            (*nops)++;
        }
    }
    while (tok_is("(")) {
        /* function parameter list: consume the balanced parentheses */
        int depth = 1;

        lex_next(&lex);
        while (depth > 0 && !cc_err && lex.current.type != TK_EOF) {
            if (tok_is("(")) {
                depth++;
            } else if (tok_is(")")) {
                depth--;
            }
            lex_next(&lex);
        }
        if (*nops < DECL_MAX_OPS) {
            ops[*nops].kind = DECL_OP_FUNC;
            ops[*nops].dim_node = 0;
            ops[*nops].dim_val = 0;
            (*nops)++;
        }
        skip_attributes();
    }
    for (i = 0; i < stars; i++) {
        if (*nops < DECL_MAX_OPS) {
            ops[*nops].kind = DECL_OP_PTR;
            ops[*nops].dim_node = 0;
            ops[*nops].dim_val = 0;
            (*nops)++;
        }
    }
    return 1;
}

static int decl_apply_ops(Type base, DeclOp *ops, int nops, Type *out,
                          int dim_nodes[CC_MAX_DIMS], int *ndims,
                          int *is_func)
{
    Type t = base;
    int pending_func = 0;
    int i;
    int dn = 0;

    *is_func = 0;
    *ndims = 0;
    /* collect dimension expressions in source (left-to-right) order */
    for (i = 0; i < nops; i++) {
        if (ops[i].kind == DECL_OP_ARRAY && dn < CC_MAX_DIMS) {
            if (dim_nodes != 0) {
                dim_nodes[dn] = ops[i].dim_node;
            }
            dn++;
        }
    }
    if (ndims != 0) {
        *ndims = dn;
    }
    for (i = nops - 1; i >= 0; i--) {
        if (ops[i].kind == DECL_OP_ARRAY) {
            type_prepend_dim(&t, ops[i].dim_val);
            if (t.dims <= CC_MAX_DIMS && t.dims >= 1) {
                t.dim[0] = (short)ops[i].dim_val;
            }
        } else if (ops[i].kind == DECL_OP_FUNC) {
            pending_func = 1;
        } else if (ops[i].kind == DECL_OP_PTR) {
            if (pending_func) {
                Type p;
                memset(&p, 0, sizeof(p));
                p.kind = TK_PTR;
                p.star = 1;
                p.pkind = TK_FUNC;
                t = p;
                pending_func = 0;
            } else {
                t = type_ptr_to(&t);
            }
        }
    }
    if (pending_func) {
        *is_func = 1;
    }
    *out = t;
    return 1;
}

static int parse_declarator(Type base, char *name, Type *out,
                            int dim_nodes[CC_MAX_DIMS], int *ndims,
                            int *is_func)
{
    DeclOp ops[DECL_MAX_OPS];
    int nops = 0;
    int has_name = 0;

    name[0] = 0;
    if (!decl_inner(name, &has_name, ops, &nops)) {
        return 0;
    }
    if (dim_nodes != 0) {
        int i;
        for (i = 0; i < CC_MAX_DIMS; i++) {
            dim_nodes[i] = 0;
        }
    }
    decl_apply_ops(base, ops, nops, out, dim_nodes, ndims, is_func);
    /* fill constant dimensions now; runtime re-evaluates expressions */
    if (out->dims > 0 && dim_nodes != 0) {
        int d;
        for (d = 0; d < out->dims && d < CC_MAX_DIMS; d++) {
            int e = dim_nodes[d];
            if (e > 0) {
                if (nodes[e].op == ND_NUM && nodes[e].aux == 0) {
                    out->dim[d] = (short)nodes[e].a;
                } else {
                    out->dim[d] = 0;
                }
            }
        }
    }
    return 1;
}

/* {1, 2, {3, 4}} -> a chain of ND_INITLIST nodes, each holding one item. */
static Type init_walk_type(Type t, int *chain, int depth, int *ok)
{
    int j;

    *ok = 1;
    for (j = 0; j < depth; j++) {
        int c = chain[j];

        if (t.dims > 0) {
            if (c < 0) {
                *ok = 0;
                return t;
            }
            t = type_index(&t);
        } else if (t.kind == TK_STRUCT) {
            if (c < 0 || c >= structs[t.sid].nfields) {
                *ok = 0;
                return t;
            }
            t = structs[t.sid].ftype[c];
        } else {
            *ok = 0;
            return t;
        }
    }
    return t;
}

static int parse_init_list(const Type *t)
{
    int head = 0;
    int *tail = &head;
    int idx = 0;

    tok_expect("{");
    while (!tok_is("}") && !cc_err) {
        int id = node_new(ND_INITLIST);
        int chain[CC_MAX_DIMS];
        int depth = 0;
        Type target = t ? *t : node_type[0];
        Type child;
        int have_child = 0;

        while (tok_is(".") || tok_is("[")) {
            if (tok_is(".")) {
                char fname[CC_NAME_LEN];
                int fi;

                lex_next(&lex);
                tok_expect_id(fname);
                if (cc_err) {
                    return head;
                }
                if (target.kind != TK_STRUCT || target.dims > 0) {
                    cc_fail("field designator in non-struct initializer");
                    return head;
                }
                fi = find_field(target.sid, fname);
                if (fi < 0) {
                    cc_fail("no such struct field in initializer");
                    return head;
                }
                if (depth < CC_MAX_DIMS) {
                    chain[depth] = fi;
                }
                depth++;
                target = structs[target.sid].ftype[fi];
                idx = fi + 1;
            } else {
                int e;
                int ii;

                lex_next(&lex);
                e = parse_cond();
                if (cc_err || e <= 0 || nodes[e].op != ND_NUM ||
                    nodes[e].aux != 0) {
                    cc_fail("array designator must be an integer constant");
                    return head;
                }
                ii = (int)nodes[e].a;
                tok_expect("]");
                if (ii < 0) {
                    cc_fail("negative array designator");
                    return head;
                }
                if (target.dims <= 0) {
                    cc_fail("array designator in non-array initializer");
                    return head;
                }
                if (depth < CC_MAX_DIMS) {
                    chain[depth] = ii;
                }
                depth++;
                target = type_index(&target);
                idx = ii + 1;
            }
        }
        if (depth > 0) {
            tok_expect("=");
        }
        child = target;
        have_child = (t != 0);
        nodes[id].aux = (int16_t)depth;
        nodes[id].b = depth > 0 ? chain[0] + 1 : 0;
        for (int z = 0; z < CC_MAX_DIMS; z++) {
            node_extra[id][z] = (z < depth) ? chain[z] : 0;
        }
        if (tok_is("{")) {
            nodes[id].a = parse_init_list(have_child ? &child : 0);
        } else {
            nodes[id].a = parse_assign();
        }
        *tail = id;
        tail = &nodes[id].d;
        /* Advance default child type for the next initializer when possible. */
        if (t != 0) {
            if (t->dims > 0) {
                /* idx tracks the top-level element index; child type same */
            }
        }
        if (tok_is(",")) {
            lex_next(&lex);
            continue;
        }
        break;
    }
    tok_expect("}");
    return head;
}

static int init_dim_count(int list)
{
    int n = 0, max = 0, item = list;
    while (item > 0) {
        int idx;
        if (nodes[item].b > 0) {
            idx = nodes[item].b - 1;
        } else {
            idx = n;
        }
        if (idx + 1 > max) max = idx + 1;
        n = idx + 1;
        item = (int)nodes[item].d;
    }
    return max;
}

static int decl_has_constexpr(void)
{
    Lexer save = lex;
    int found = 0;
    int guard = 0;
    while (guard++ < 16) {
        if (tok_is("constexpr")) {
            found = 1;
            break;
        }
        if (is_type_qualifier_word() || tok_is("alignas") || tok_is("_Alignas")) {
            if (tok_is("alignas") || tok_is("_Alignas")) {
                lex = save;
                return found;
            }
            lex_next(&lex);
            continue;
        }
        break;
    }
    lex = save;
    return found;
}

/* One declaration statement: one or more declarators, optional initialisers,
   ending at ';'. */
static int parse_decl_rest(Type base, int force_global, const char *first,
                           int is_static, int is_constexpr)
{
    int list = 0;
    int *tail = &list;
    int use_first = (first != 0);

    (void)use_first;
    for (;;) {
        char name[CC_NAME_LEN];
        int slot;
        int decl;
        int is_global;
        int d;
        int dim_nodes[CC_MAX_DIMS];
        int ndims = 0;
        int is_func = 0;
        Type t;

        if (!parse_declarator(base, name, &t, dim_nodes, &ndims, &is_func)) {
            return list;
        }
        if (name[0] == 0) {
            cc_fail("identifier expected");
            return list;
        }
        if (is_func) {
            /* A function declaration reached through the variable path. */
            cc_fail("function declaration not allowed here");
            return list;
        }
        is_global = force_global || (parsing == 0);
        slot = declare_var(name, is_global);
        if (cc_err) {
            return list;
        }
        d = (int)t.dims;
        if (d > CC_MAX_DIMS) d = CC_MAX_DIMS;
        decl = node_new(ND_DECL);
        nodes[decl].a = slot;
        nodes[decl].b = is_global;
        nodes[decl].aux = (int16_t)d;
        nodes[decl].e = (is_static && !is_global) ? 1 : 0;
        for (int z = 0; z < CC_MAX_DIMS; z++) {
            node_extra[decl][z] = (z < d) ? dim_nodes[z] : 0;
        }
        if (tok_is("=")) {
            lex_next(&lex);
            if (tok_is("{")) {
                nodes[decl].c = parse_init_list(&t);
            } else {
                nodes[decl].c = parse_assign();
            }
            if (t.kind == TK_AUTO && nodes[decl].c > 0) {
                Type it = node_type[nodes[decl].c];
                if (it.dims > 0) {
                    it = type_decay(&it);
                }
                t = it;
                if (t.kind == TK_AUTO) {
                    cc_fail("auto type cannot be deduced");
                    return list;
                }
            }
            if (t.dims > 0 && t.dim[t.dims - 1] == 0 && nodes[decl].c > 0) {
                int cnode = nodes[decl].c;
                if (nodes[cnode].op == ND_STR) {
                    t.dim[t.dims - 1] = node_type[cnode].dim[0];
                } else if (nodes[cnode].op == ND_INITLIST) {
                    int cnt = init_dim_count(cnode);
                    if (cnt > 0) t.dim[t.dims - 1] = (short)cnt;
                }
            }
        } else if (t.kind == TK_AUTO) {
            cc_fail("auto variable needs an initializer");
            return list;
        }
        if (is_global) {
            global_type[slot] = t;
        } else {
            var_type[parsing - funcs][slot] = t;
        }
        if (is_constexpr && nodes[decl].c != 0 && t.dims == 0) {
            Num cv;
            if (const_eval_node(nodes[decl].c, &cv) && !cc_err) {
                add_const_value(name, &t, cv);
            }
        }
        *tail = decl;
        tail = &nodes[decl].d;
        if (cc_err) {
            return list;
        }
        if (tok_is(",")) {
            lex_next(&lex);
            continue;
        }
        break;
    }
    tok_expect(";");
    return list;
}

static int parse_decl(void)
{
    Type t;
    int is_static = 0;
    int is_constexpr = 0;

    if (tok_is("static")) {
        is_static = 1;
    }
    is_constexpr = decl_has_constexpr();
    if (!parse_type_mode(&t, 0)) {
        cc_fail("type expected");
        return 0;
    }
    if (tok_is(";")) {
        lex_next(&lex);
        return 0;
    }
    return parse_decl_rest(t, 0, 0, is_static, is_constexpr);
}

static void parse_static_assert_decl(void)
{
    int e;

    lex_next(&lex);                /* _Static_assert / static_assert */
    tok_expect("(");
    e = parse_assign();
    if (!cc_err && !num_truth(eval(e))) {
        cc_fail("static assertion failed");
    }
    if (tok_is(",")) {
        lex_next(&lex);
        if (lex.current.type == TK_STR) {
            lex_next(&lex);
        } else {
            cc_fail("string literal expected");
        }
    }
    tok_expect(")");
    tok_expect(";");
}

static int parse_stmt(void)
{
    skip_attributes();
    if (tok_is(";")) {
        lex_next(&lex);
        return 0;
    }
    if (tok_is("_Static_assert") || tok_is("static_assert")) {
        parse_static_assert_decl();
        return 0;
    }
    if (tok_is("goto")) {
        int id;
        char lname[CC_NAME_LEN];

        lex_next(&lex);
        tok_expect_id(lname);
        tok_expect(";");
        id = node_new(ND_GOTO);
        nodes[id].a = cc_intern_string(lname);
        return id;
    }
    if (tok_is_id()) {
        Lexer save = lex;
        char lname[CC_NAME_LEN];

        strcpy(lname, lex.current.text);
        lex_next(&lex);
        if (tok_is(":")) {
            int id;

            lex_next(&lex);
            id = node_new(ND_LABEL);
            nodes[id].a = cc_intern_string(lname);
            nodes[id].b = parse_stmt();
            return id;
        }
        lex = save;
    }
    if (tok_is("{")) {
        return parse_block();
    }
    if (tok_is("typedef")) {
        parse_typedef();
        return 0;
    }
    if (is_type_start()) {
        return parse_decl();
    }
    if (tok_is("if")) {
        int id;

        lex_next(&lex);
        tok_expect("(");
        id = node_new(ND_IF);
        nodes[id].a = parse_expr();
        tok_expect(")");
        nodes[id].b = parse_stmt();
        if (tok_is("else")) {
            lex_next(&lex);
            nodes[id].c = parse_stmt();
        }
        return id;
    }
    if (tok_is("while")) {
        int id;

        lex_next(&lex);
        tok_expect("(");
        id = node_new(ND_WHILE);
        nodes[id].a = parse_expr();
        tok_expect(")");
        nodes[id].b = parse_stmt();
        return id;
    }
    if (tok_is("do")) {
        int id;

        lex_next(&lex);
        id = node_new(ND_DOWHILE);
        nodes[id].a = parse_stmt();
        tok_expect("while");
        tok_expect("(");
        nodes[id].b = parse_expr();
        tok_expect(")");
        tok_expect(";");
        return id;
    }
    if (tok_is("switch")) {
        int id;

        lex_next(&lex);
        tok_expect("(");
        id = node_new(ND_SWITCH);
        nodes[id].a = parse_expr();
        tok_expect(")");
        nodes[id].b = parse_stmt();
        return id;
    }
    if (tok_is("case")) {
        int id;
        int e;

        lex_next(&lex);
        e = parse_expr();
        tok_expect(":");
        id = node_new(ND_CASE);
        nodes[id].a = num_to_int(eval(e));
        nodes[id].aux = 0;
        return id;
    }
    if (tok_is("default")) {
        int id;

        lex_next(&lex);
        tok_expect(":");
        id = node_new(ND_CASE);
        nodes[id].a = 0;
        nodes[id].aux = 1;
        return id;
    }
    if (tok_is("for")) {
        int id;
        int for_mark = parsing ? parsing->nvars : 0;
        int for_const_mark = nconsts;

        lex_next(&lex);
        tok_expect("(");
        id = node_new(ND_FOR);
        if (tok_is(";")) {
            lex_next(&lex);
        } else if (is_type_start()) {
            nodes[id].a = parse_decl();
        } else {
            int e = parse_expr();
            int wrap = node_new(ND_EXPR);

            nodes[wrap].a = e;
            nodes[id].a = wrap;
            tok_expect(";");
        }
        if (!tok_is(";")) {
            nodes[id].b = parse_expr();
        }
        tok_expect(";");
        if (!tok_is(")")) {
            nodes[id].c = parse_expr();
        }
        tok_expect(")");
        nodes[id].e = parse_stmt();
        if (parsing != 0) {
            int z;
            for (z = for_mark; z < parsing->nvars; z++) {
                parse_var_active[z] = 0;
            }
        }
        nconsts = for_const_mark;
        return id;
    }
    if (tok_is("return")) {
        int id;

        lex_next(&lex);
        id = node_new(ND_RETURN);
        if (!tok_is(";")) {
            nodes[id].a = parse_expr();
        }
        tok_expect(";");
        return id;
    }
    if (tok_is("break")) {
        int id = node_new(ND_BREAK);

        lex_next(&lex);
        tok_expect(";");
        return id;
    }
    if (tok_is("continue")) {
        int id = node_new(ND_CONTINUE);

        lex_next(&lex);
        tok_expect(";");
        return id;
    }
    if (tok_is(";")) {
        int id = node_new(ND_EMPTY);

        lex_next(&lex);
        return id;
    }
    {
        int id = node_new(ND_EXPR);

        nodes[id].a = parse_expr();
        tok_expect(";");
        return id;
    }
}

static int parse_block(void)
{
    int id;
    int list = 0;
    int *tail = &list;
    int mark = parsing ? parsing->nvars : 0;
    int const_mark = nconsts;

    tok_expect("{");
    if (parse_scope_depth < 60) parse_scope_depth++;
    while (!tok_is("}") && !cc_err) {
        int stmt = parse_stmt();

        if (cc_err) {
            return 0;
        }
        if (stmt != 0) {
            *tail = stmt;
            /* A declaration may return a chain of declarators linked
               through .d (int a=1, b=2;).  Walk to the true end. */
            while (nodes[*tail].d != 0) {
                tail = &nodes[*tail].d;
            }
            tail = &nodes[*tail].d;
        }
    }
    tok_expect("}");
    if (parsing != 0) {
        int z;
        for (z = mark; z < parsing->nvars; z++) {
            parse_var_active[z] = 0;
        }
    }
    if (parse_scope_depth > 0) parse_scope_depth--;
    nconsts = const_mark;
    id = node_new(ND_BLOCK);
    nodes[id].a = list;
    return id;
}

/* function definition at top level: int name(params) { ... } */
static int parse_function(int func_index, const char *name,
                          const Type *ret)
{
    int p = 0;

    parsing = &funcs[func_index];
    funcs[func_index].nparams = 0;
    funcs[func_index].nvars = 0;
    funcs[func_index].is_variadic = 0;
    funcs[func_index].ret_type = *ret;
    strcpy(funcs[func_index].name, name);
    memset(parse_var_active, 0, sizeof(parse_var_active));
    parse_scope_depth = 0;

    tok_expect("(");
    /* "(void)" means an empty parameter list. */
    if (tok_is("void")) {
        Lexer save = lex;

        lex_next(&lex);
        if (tok_is(")")) {
            /* empty */
        } else {
            lex = save;
        }
    }
    while (!tok_is(")") && !cc_err) {
        char pname[CC_NAME_LEN];
        char pname_buf[CC_NAME_LEN];
        int slot;
        Type base;
        Type pt;
        int dim_nodes[CC_MAX_DIMS];
        int ndims = 0;
        int is_funcptr = 0;

        skip_attributes();
        if (tok_is("...")) {
            funcs[func_index].is_variadic = 1;
            lex_next(&lex);
            break;
        }
        if (tok_is(".")) {
            funcs[func_index].is_variadic = 1;
            while (tok_is(".")) lex_next(&lex);
            break;
        }
        if (!parse_type_mode(&base, 0)) {
            cc_fail("parameter type expected");
            return 0;
        }
        if (!parse_declarator(base, pname, &pt, dim_nodes, &ndims, &is_funcptr)) {
            return 0;
        }
        (void)ndims;
        if (pt.dims > 0) {
            /* array parameter adjusts to pointer to element */
            Type elem = type_index(&pt);
            pt = type_ptr_to(&elem);
            pt.dims = 0;
        } else if (is_funcptr && pt.kind == TK_FUNC) {
            pt = type_ptr_to(&pt);
            pt.pkind = TK_FUNC;
        }
        if (pname[0] == 0) {
            /* unnamed parameter in a prototype: give it a private slot name */
            int n = p;
            int len = 0;
            char digits[12];
            strcpy(pname_buf, "__p");
            len = 3;
            if (n == 0) digits[0] = '0', pname_buf[len++] = '0';
            else {
                int nd = 0;
                while (n > 0) { digits[nd++] = (char)('0' + n % 10); n /= 10; }
                while (nd > 0) pname_buf[len++] = digits[--nd];
            }
            pname_buf[len] = 0;
            strcpy(pname, pname_buf);
        }
        slot = declare_var(pname, 0);
        if (cc_err) {
            return 0;
        }
        if (slot >= 0 && slot < CC_MAX_VARS) {
            var_type[func_index][slot] = pt;
        }
        if (p < CC_MAX_PARAMS) {
            strcpy(param_names[func_index][p], pname);
            p++;
        }
        if (tok_is(",")) {
            lex_next(&lex);
            continue;
        }
        break;
    }
    tok_expect(")");
    funcs[func_index].nparams = p;
    funcs[func_index].used = 1;
    if (tok_is(";")) {
        lex_next(&lex);
        funcs[func_index].body = 0;
        memset(parse_var_active, 0, sizeof(parse_var_active));
        parsing = 0;
        return 0;
    }
    funcs[func_index].body = parse_block();
    memset(parse_var_active, 0, sizeof(parse_var_active));
    parsing = 0;
    return funcs[func_index].body;
}

/* ---- runtime ---------------------------------------------------------- */

static Frame frames[CC_MAX_DEPTH];
static int depth;

static int frame_func[CC_MAX_DEPTH];
static int va_frame_base[CC_MAX_DEPTH];
static int va_frame_count[CC_MAX_DEPTH];

static int flow; /* 0 normal, 1 break, 2 continue, 3 return */
static int goto_pending;
static int goto_target;
static Num return_value;

static void out_num(int32_t value, int base, int width, char pad)
{
    char buf[12];
    int n = 0;
    int negative = 0;
    int fill;
    uint32_t v;

    if (value < 0 && base == 10) {
        negative = 1;
        /* Safe absolute value that also covers INT32_MIN without signed
         * overflow (-(value+1)+1 == |value| for every negative int32). */
        v = (uint32_t)(-(value + 1)) + 1u;
    } else {
        v = (uint32_t)value;
    }
    if (v == 0) {
        buf[n++] = '0';
    }
    while (v > 0) {
        int d = (int)(v % (uint32_t)base);

        buf[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        v /= (uint32_t)base;
    }
    /* Width counts the sign too.  Zero padding puts the sign first; space
     * padding puts the sign after the blanks (standard right alignment). */
    fill = width - n - (negative ? 1 : 0);
    if (fill < 0) {
        fill = 0;
    }
    if (pad == '0') {
        if (negative) {
            cc_char('-');
        }
        while (fill-- > 0) {
            cc_char('0');
        }
    } else {
        while (fill-- > 0) {
            cc_char(' ');
        }
        if (negative) {
            cc_char('-');
        }
    }
    while (n > 0) {
        cc_char(buf[--n]);
    }
}

/* Unsigned rendering for %u/%o/%x (no sign, base 8/10/16). */
static void out_num_u(uint32_t value, int base, int width, char pad)
{
    char buf[12];
    int n = 0;

    if (value == 0) {
        buf[n++] = '0';
    }
    while (value > 0) {
        int d = (int)(value % (uint32_t)base);

        buf[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        value /= (uint32_t)base;
    }
    while (width > n) {
        cc_char(pad);
        width--;
    }
    while (n > 0) {
        cc_char(buf[--n]);
    }
}

/* Freestanding 64-bit division (no libgcc on the bare-metal target). */
static uint64_t cc_udivmod64(uint64_t n, uint64_t d, uint64_t *rem)
{
    uint64_t q = 0;
    uint64_t r = 0;
    int i;

    if (d == 0) {
        if (rem) *rem = 0;
        return 0;
    }
    for (i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) {
            r -= d;
            q |= ((uint64_t)1 << i);
        }
    }
    if (rem) *rem = r;
    return q;
}

static uint64_t cc_uabs64(int64_t v)
{
    return v < 0 ? (uint64_t)(-(v + 1)) + 1u : (uint64_t)v;
}

static int64_t cc_sdiv64(int64_t a, int64_t b)
{
    int neg = (a < 0) != (b < 0);
    uint64_t q = cc_udivmod64(cc_uabs64(a), cc_uabs64(b), 0);

    return (int64_t)(neg ? (0u - q) : q);
}

static int64_t cc_smod64(int64_t a, int64_t b)
{
    int neg = (a < 0);
    uint64_t r = 0;

    cc_udivmod64(cc_uabs64(a), cc_uabs64(b), &r);
    return (int64_t)(neg ? (0u - r) : r);
}

/* Signed/unsigned 64-bit rendering for %lld / %llu / %llx / %llo. */
static void out_num64(int64_t value, int base, int width, char pad, int uns)
{
    char buf[24];
    int n = 0;
    int negative = 0;
    int fill;
    uint64_t v;

    if (!uns && value < 0 && base == 10) {
        negative = 1;
        v = (uint64_t)(-(value + 1)) + 1u;
    } else {
        v = (uint64_t)value;
    }
    if (v == 0) {
        buf[n++] = '0';
    }
    while (v > 0) {
        uint64_t r = 0;
        int d;

        v = cc_udivmod64(v, (uint64_t)base, &r);
        d = (int)r;
        buf[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
    }
    fill = width - n - (negative ? 1 : 0);
    if (fill < 0) {
        fill = 0;
    }
    if (negative && pad == '0') {
        cc_char('-');
    }
    while (fill > 0 && pad != '0') {
        cc_char(' ');
        fill--;
    }
    if (negative && pad != '0') {
        cc_char('-');
    }
    while (fill > 0) {
        cc_char('0');
        fill--;
    }
    if (negative && pad == '0') {
        /* sign already emitted above */
    }
    while (n > 0) {
        cc_char(buf[--n]);
    }
}

/* Fixed point rendering for %f: integer part, then "prec" decimal digits. */
static void out_fixed(double v, int prec)
{
    uint64_t ip;
    double frac;
    int i;

    if (v != v) {
        cc_text("nan");
        return;
    }
    if (v < 0.0) {
        cc_char('-');
        v = -v;
    }
    if (v > 1.0e18) {
        cc_text("inf");
        return;
    }
    /* Round half up before truncating, so %.2f of 2.928968 is 2.93. */
    {
        double scale = 1.0;

        for (i = 0; i < prec; i++) {
            scale *= 0.1;
        }
        v += 0.5 * scale;
    }
    ip = (uint64_t)v;
    out_num64((int64_t)ip, 10, 0, ' ', 1);
    /* No decimal point when precision is 0 (%.0f / %.0e / %.0g). */
    if (prec > 0) {
        cc_char('.');
        frac = v - (double)ip;
        for (i = 0; i < prec; i++) {
            int d;

            frac *= 10.0;
            d = (int)frac;
            if (d > 9) {
                d = 9;
            }
            frac -= (double)d;
            cc_char((char)('0' + d));
        }
    }
}

/* Scientific notation for %e: 1.234568e+02. */
static void out_exp(double v, int prec)
{
    int exp = 0;
    int ae;

    if (v != v) {
        cc_text("nan");
        return;
    }
    if (v < 0.0) {
        cc_char('-');
        v = -v;
    }
    if (v == 0.0) {
        out_fixed(0.0, prec);
        cc_text("e+00");
        return;
    }
    while (v >= 10.0) {
        v /= 10.0;
        exp++;
    }
    while (v < 1.0) {
        v *= 10.0;
        exp--;
    }
    out_fixed(v, prec);
    cc_char('e');
    cc_char(exp >= 0 ? '+' : '-');
    ae = exp >= 0 ? exp : -exp;
    if (ae < 10) {
        cc_char('0');
    }
    out_num(ae, 10, 0, ' ');
}

/* %g: precision counts significant digits.  Fixed point when the exponent
 * is in range, scientific otherwise; trailing zeros and the dot are removed. */
static void out_g(double v, int prec)
{
    char tmp[96];
    int n = 0;
    int ip0;
    int ip;
    int frac_digits;
    double frac;
    double av;
    double scale = 1.0;
    int exp = 0;
    int i;
    int k;

    /* For %g an explicit precision of 0 means 1 significant digit (C rule);
     * the omitted precision arrives as 6 from do_printf. */
    if (prec <= 0) {
        prec = (prec == 0) ? 1 : 6;
    }
    if (v != v) {
        cc_text("nan");
        return;
    }
    av = v < 0.0 ? -v : v;
    if (av != 0.0) {
        double t = av;

        while (t >= 10.0) {
            t /= 10.0;
            exp++;
        }
        while (t < 1.0) {
            t *= 10.0;
            exp--;
        }
    }
    if (av != 0.0 && (exp < -4 || exp >= prec)) {
        out_exp(v, prec - 1);
        return;
    }
    /* Fixed point: prec significant digits = (exp+1) integer digits plus
     * frac_digits fractional digits.  e.g. prec=6, exp=4 -> 1 frac digit. */
    frac_digits = prec - 1 - exp;
    if (frac_digits < 0) {
        frac_digits = 0;
    }
    if (frac_digits > 64) {
        frac_digits = 64;
    }
    for (i = 0; i < frac_digits; i++) {
        scale *= 0.1;
    }
    av += 0.5 * scale;
    if (v < 0.0) {
        tmp[n++] = '-';
    }
    ip0 = (int)av;
    ip = ip0;
    {
        char ib[16];
        int m = 0;

        if (ip == 0) {
            ib[m++] = '0';
        }
        while (ip > 0) {
            ib[m++] = (char)('0' + ip % 10);
            ip /= 10;
        }
        while (m > 0) {
            tmp[n++] = ib[--m];
        }
    }
    frac = av - (double)ip0;
    if (frac_digits > 0) {
        tmp[n++] = '.';
        for (k = 0; k < frac_digits; k++) {
            int d;

            frac *= 10.0;
            d = (int)frac;
            if (d > 9) {
                d = 9;
            }
            frac -= (double)d;
            tmp[n++] = (char)('0' + d);
        }
        while (n > 0 && tmp[n - 1] == '0') {
            n--;
        }
        if (n > 0 && tmp[n - 1] == '.') {
            n--;
        }
    }
    tmp[n] = 0;
    cc_text(tmp);
}

/* Store through a typed slot: double slots keep the fraction, int slots
   truncate.  Strings pass through untouched so printf("%s", x) still works. */
static Num coerce(Num v, int want_double)
{
    if (v.kind == NUM_STR) {
        return v;
    }
    if (want_double) {
        return num_dbl(v.d);
    }
    return num_int(num_to_int(v));
}

static int resolve_function(const char *name)
{
    int i;

    for (i = 0; i < nfuncs; i++) {
        if (funcs[i].used && strcmp(funcs[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static Num eval(int node);
static int exec(int node);
static void do_printf(int nargs, const Num *args);

static Type *slot_type(int slot, int is_global)
{
    static Type none;

    if (is_global) {
        if (slot < 0 || slot >= nglobals) {
            return &none;
        }
        return &global_type[slot];
    }
    if (depth <= 0 || slot < 0 || slot >= CC_MAX_VARS) {
        return &none;
    }
    return &frames[depth - 1].types[slot];
}

static int slot_addr(int slot, int is_global)
{
    if (is_global) {
        return (slot >= 0 && slot < nglobals) ? global_addr[slot] : 0;
    }
    if (depth <= 0 || slot < 0 || slot >= CC_MAX_VARS) {
        return 0;
    }
    return frames[depth - 1].addr[slot];
}

/* An assignable place: where it is and what lives there. */
typedef struct {
    int  addr;
    Type type;
    int  ok;
    int  bitoff;
    int  bitwidth;
} Lval;

static Num eval(int node);

/* Work out the address of a variable, an element, a dereference or a
   struct member, plus the type stored there. */
static void addr_of(int node, Lval *out)
{
    memset(out, 0, sizeof(*out));
    if (node <= 0 || cc_err) {
        return;
    }
    if (nodes[node].op == ND_CALL) {
        /* a struct-returning call is a temporary object we can address */
        Num v = eval(node);

        if (!cc_err && v.kind == NUM_STRUCT) {
            out->addr = (int)v.d;
            out->type = node_type[node];
            out->ok = 1;
        }
        return;
    }
    if (nodes[node].op == ND_COMPLIT) {
        complit_prepare(node);
        if (!cc_err) {
            out->addr = (int)nodes[node].b;
            out->type = node_type[node];
            out->ok = 1;
        }
        return;
    }

    switch (nodes[node].op) {
    case ND_VAR: {
        int slot = (int)nodes[node].a;
        int is_global = (int)nodes[node].b;
        int a = slot_addr(slot, is_global);

        if (a == 0) {
            cc_fail("variable used before its declaration");
            return;
        }
        out->addr = a;
        out->type = *slot_type(slot, is_global);
        out->ok = 1;
        return;
    }
    case ND_DEREF: {
        Num p = eval(nodes[node].a);

        if (cc_err) {
            return;
        }
        if (p.kind != NUM_PTR) {
            cc_fail("dereference of a non-pointer");
            return;
        }
        if ((int32_t)p.d == 0) {
            cc_fail("dereference of a null pointer");
            return;
        }
        out->addr = (int)p.d;
        out->type = node_type[node];
        out->ok = 1;
        return;
    }
    case ND_INDEX: {
        Lval base;
        int i;

        addr_of((int)nodes[node].a, &base);
        if (!base.ok) {
            return;
        }
        i = (int)num_to_int(eval(nodes[node].b));
        if (cc_err) {
            return;
        }

        if (base.type.dims > 0) {
            int step = array_step(&base.type, 0);

            if (i < 0 || i >= base.type.dim[0]) {
                cc_fail("array index out of range");
                return;
            }
            out->addr = base.addr + i * step;
            out->type.kind = base.type.kind;
            out->type.sid = base.type.sid;
            out->type.dims = (signed char)(base.type.dims - 1);
            for (int di = 0; di + 1 < CC_MAX_DIMS; di++) {
                out->type.dim[di] = base.type.dim[di + 1];
            }
            out->type.dim[CC_MAX_DIMS - 1] = 0;
            out->ok = 1;
            return;
        }
        if (base.type.kind == TK_PTR) {
            int step = ptr_step(&base.type);
            Num p = mem_load(base.addr, &base.type);

            if (cc_err) {
                return;
            }
            out->addr = (int)p.d + i * step;
            out->type = type_deref(&base.type);
            out->ok = 1;
            return;
        }
        cc_fail("subscript applied to something that is not an array");
        return;
    }
    case ND_MEMBER: {
        Lval base;
        int sid = (int)nodes[node].b;
        int idx = (int)nodes[node].c;

        addr_of((int)nodes[node].a, &base);
        if (!base.ok) {
            return;
        }
        if (sid < 0 || sid >= nstructs || idx < 0 ||
            idx >= structs[sid].nfields) {
            cc_fail("bad struct member");
            return;
        }
        out->addr = base.addr + structs[sid].foff[idx];
        out->type = structs[sid].ftype[idx];
        out->bitoff = structs[sid].bito[idx];
        out->bitwidth = structs[sid].bitw[idx];
        out->ok = 1;
        return;
    }
    default:
        break;
    }
    cc_fail("assignment needs a variable");
}

/* Recursively apply a brace initializer list to an object.  Supports
   nested braces, brace elision, array/field designators with chains, and
   designated nested aggregates. */
static void init_braced(int addr, const Type *t, int list);

static void init_item_value(int addr, const Type *t, int item)
{
    int val = item > 0 ? (int)nodes[item].a : 0;
    int strnode = 0;

    if (item > 0 && nodes[item].op == ND_STR) strnode = item;
    else if (val > 0 && nodes[val].op == ND_STR) strnode = val;

    if (t->dims > 0) {
        if (strnode > 0 && t->kind == TK_CHAR) {
            /* string literal initialising a char array */
            const char *s = strings[(int)nodes[strnode].a];
            int n = (int)strlen(s) + 1;
            int cap = type_size(t);
            int i;
            if (n > cap) n = cap;
            for (i = 0; i < n && i < cap; i++) {
                cc_mem[addr + i] = s[i] < 0 ? (unsigned char)s[i] : (unsigned char)s[i];
            }
            return;
        }
        if (val > 0 && nodes[val].op == ND_INITLIST) {
            init_braced(addr, t, val);
        }
        return;
    }
    if (t->kind == TK_STRUCT) {
        if (val > 0 && nodes[val].op == ND_INITLIST) {
            int k = 0;
            init_braced(addr, t, val);
            (void)k;
        } else if (val > 0) {
            Num v = eval(val);
            if (!cc_err) mem_store(addr, t, v);
        }
    } else {
        Type st = *t;
        st.dims = 0;
        if (val > 0) {
            Num v = eval(val);
            if (!cc_err) mem_store(addr, &st, v);
        }
    }
}

/* Consume initializers from *listp to fill the object (addr, *t).  If the
   list is brace-enclosed, init_braced() calls this with its first item.
   Stops when the object is full or the list ends. */
static void init_consume(int addr, const Type *t, int *listp)
{
    int list = *listp;

    if (t->dims > 0) {
        int total = 1;
        int d;
        int idx = 0;
        Type elem;
        int step;

        for (d = 0; d < t->dims; d++) {
            total *= t->dim[d] > 0 ? t->dim[d] : 0;
        }
        elem = type_index(t);
        step = array_step(t, 0);
        if (step <= 0) step = 1;
        while (list != 0 && !cc_err) {
            int item = list;
            int val = (int)nodes[item].a;
            int depth = (int)nodes[item].aux;

            if (depth > 0) {
                /* A designator at this level.  First component selects the
                   element index; remaining components navigate within it. */
                int chain[CC_MAX_DIMS];
                int z;
                int subaddr;
                Type sub;
                int ok = 1;

                for (z = 0; z < depth && z < CC_MAX_DIMS; z++) {
                    chain[z] = node_extra[item][z];
                }
                if (chain[0] < 0 || chain[0] >= t->dim[0]) {
                    cc_fail("array designator out of range");
                    return;
                }
                subaddr = addr + chain[0] * step;
                sub = elem;
                for (z = 1; z < depth && ok; z++) {
                    int c = chain[z];
                    if (sub.dims > 0) {
                        if (c < 0 || c >= sub.dim[0]) { ok = 0; break; }
                        subaddr += c * array_step(&sub, 0);
                        sub = type_index(&sub);
                    } else if (sub.kind == TK_STRUCT) {
                        if (c < 0 || c >= structs[sub.sid].nfields) { ok = 0; break; }
                        subaddr += structs[sub.sid].foff[c];
                        sub = structs[sub.sid].ftype[c];
                    } else {
                        ok = 0;
                    }
                }
                if (!ok) {
                    cc_fail("bad designator chain");
                    return;
                }
                init_item_value(subaddr, &sub, item);
                list = (int)nodes[item].d;
                idx = chain[0] + 1;
                continue;
            }
            /* No designator */
            if (idx >= total) {
                break;
            }
            if (val > 0 && nodes[val].op == ND_INITLIST) {
                init_braced(addr + idx * step, &elem, val);
                list = (int)nodes[item].d;
                idx++;
                continue;
            }
            if (val > 0 && nodes[val].op == ND_STR && t->kind == TK_CHAR && t->dims == 1) {
                /* char array initialised by a string literal consumes one
                   "element" and the whole array is filled */
                init_item_value(addr, t, item);
                list = (int)nodes[item].d;
                idx = total;
                break;
            }
            if (elem.dims > 0 || elem.kind == TK_STRUCT) {
                /* brace elision: fill one subaggregate from flat scalars */
                int save = list;
                init_consume(addr + idx * step, &elem, &list);
                if (list == save) {
                    /* unable to consume: avoid infinite loop */
                    list = (int)nodes[item].d;
                    idx++;
                } else {
                    idx++;
                }
                continue;
            }
            {
                Type st = elem;
                st.dims = 0;
                {
                    Num v = eval(val);
                    if (cc_err) return;
                    mem_store(addr + idx * step, &st, v);
                }
                list = (int)nodes[item].d;
                idx++;
            }
        }
        *listp = list;
        return;
    }
    if (t->kind == TK_STRUCT) {
        int sid = t->sid;
        int fi = 0;
        int nf = (sid >= 0 && sid < nstructs) ? structs[sid].nfields : 0;

        while (list != 0 && !cc_err) {
            int item = list;
            int val = (int)nodes[item].a;
            int depth = (int)nodes[item].aux;
            Type ft;
            int fa;

            if (depth > 0) {
                int chain[CC_MAX_DIMS];
                int z;
                int subaddr;
                Type sub;
                int ok = 1;

                for (z = 0; z < depth && z < CC_MAX_DIMS; z++) {
                    chain[z] = node_extra[item][z];
                }
                if (chain[0] < 0 || chain[0] >= nf) {
                    cc_fail("struct designator out of range");
                    return;
                }
                subaddr = addr + structs[sid].foff[chain[0]];
                sub = structs[sid].ftype[chain[0]];
                for (z = 1; z < depth && ok; z++) {
                    int c = chain[z];
                    if (sub.dims > 0) {
                        if (c < 0 || c >= sub.dim[0]) { ok = 0; break; }
                        subaddr += c * array_step(&sub, 0);
                        sub = type_index(&sub);
                    } else if (sub.kind == TK_STRUCT) {
                        if (c < 0 || c >= structs[sub.sid].nfields) { ok = 0; break; }
                        subaddr += structs[sub.sid].foff[c];
                        sub = structs[sub.sid].ftype[c];
                    } else {
                        ok = 0;
                    }
                }
                if (!ok) {
                    cc_fail("bad designator chain");
                    return;
                }
                init_item_value(subaddr, &sub, item);
                fi = chain[0] + 1;
                if (structs[sid].is_union) break;
                list = (int)nodes[item].d;
                continue;
            }
            if (fi >= nf) {
                break;
            }
            ft = structs[sid].ftype[fi];
            fa = addr + structs[sid].foff[fi];
            if (val > 0 && nodes[val].op == ND_INITLIST) {
                init_braced(fa, &ft, val);
                list = (int)nodes[item].d;
            } else if (ft.dims > 0 || ft.kind == TK_STRUCT) {
                int save = list;
                init_consume(fa, &ft, &list);
                if (list == save) {
                    init_item_value(fa, &ft, item);
                    list = (int)nodes[item].d;
                }
            } else if (structs[sid].bitw[fi] > 0) {
                Num v = eval(val);
                if (cc_err) return;
                bit_store(fa, sid, fi, v);
                list = (int)nodes[item].d;
            } else {
                Type et = ft;
                et.dims = 0;
                if (val > 0) {
                    Num v = eval(val);
                    if (cc_err) return;
                    mem_store(fa, &et, v);
                }
                list = (int)nodes[item].d;
            }
            fi++;
            if (structs[sid].is_union) {
                break;
            }
        }
        *listp = list;
        return;
    }
    /* scalar */
    if (list != 0) {
        int item = list;
        init_item_value(addr, t, item);
        *listp = (int)nodes[item].d;
    }
}

static void init_braced(int addr, const Type *t, int list)
{
    Type tmp = *t;
    /* Infer [] for an incomplete array from the number of initializers. */
    if (tmp.dims > 0 && tmp.dim[tmp.dims - 1] == 0) {
        int cnt = 0;
        int cursor = list;
        if (tmp.kind == TK_CHAR && cursor != 0 && nodes[cursor].a > 0 &&
            nodes[nodes[cursor].a].op == ND_STR) {
            const char *sv = strings[(int)nodes[nodes[cursor].a].a];
            tmp.dim[tmp.dims - 1] = (short)(strlen(sv) + 1);
        } else {
            int total_inner = 1;
            for (int d = 0; d + 1 < tmp.dims; d++) total_inner *= tmp.dim[d];
            while (cursor != 0) {
                int it = cursor;
                int val = (int)nodes[it].a;
                if (nodes[it].aux > 0 && node_extra[it][0] + 1 > cnt) {
                    cnt = node_extra[it][0] + 1;
                } else if (val > 0 && nodes[val].op == ND_INITLIST) {
                    cnt++;
                } else if (tmp.dims > 1 && (nodes[it].aux == 0)) {
                    /* flat scalars fill inner subaggregates together */
                    int inner = 0;
                    int p = cursor;
                    while (p != 0) { inner++; p = (int)nodes[p].d; }
                    cnt = (inner + total_inner - 1) / total_inner;
                    break;
                } else {
                    cnt++;
                }
                cursor = (int)nodes[it].d;
            }
            tmp.dim[tmp.dims - 1] = (short)cnt;
        }
    }
    {
        int lp = list;
        init_consume(addr, &tmp, &lp);
    }
}

/* Compatibility wrappers used by declarations and compound literals. */
static void init_fill(int addr, const Type *t, int list, int *k, int total)
{
    (void)k;
    (void)total;
    if (list > 0 && nodes[list].op == ND_STR && t->dims > 0 && t->kind == TK_CHAR) {
        init_item_value(addr, t, list);
        return;
    }
    if (list > 0 && nodes[list].op == ND_INITLIST) {
        init_braced(addr, t, list);
        return;
    }
    init_item_value(addr, t, list);
}

static void init_struct(int addr, int sid, int list)
{
    Type st;
    memset(&st, 0, sizeof(st));
    st.kind = TK_STRUCT;
    st.sid = (short)sid;
    init_braced(addr, &st, list);
}

/* Usual arithmetic, with pointer steps applied when one side is a pointer. */
static Num arith(char op, Num x, Num y)
{
    int dbl = (x.kind == NUM_DBL || y.kind == NUM_DBL);

    if (dbl) {
        double a = num_to_double(x);
        double b = num_to_double(y);

        switch (op) {
        case '+':
            return num_dbl(a + b);
        case '-':
            return num_dbl(a - b);
        case '*':
            return num_dbl(a * b);
        case '/':
            return num_dbl(a / b);
        default:
            break;
        }
    }
    if ((x.kind == NUM_INT && x.ll) || (y.kind == NUM_INT && y.ll)) {
        int uns = (x.kind == NUM_INT && x.ll && x.uns) ||
                  (y.kind == NUM_INT && y.ll && y.uns);
        int64_t sx = num_to_ll(x);
        int64_t sy = num_to_ll(y);
        uint64_t ux = num_to_ull(x);
        uint64_t uy = num_to_ull(y);
        uint64_t r = 0;
        int64_t sr = 0;
        int s = 1;

        switch (op) {
        case '+':
            r = ux + uy;
            sr = (int64_t)(ux + uy);
            break;
        case '-':
            r = ux - uy;
            sr = (int64_t)(ux - uy);
            break;
        case '*':
            r = ux * uy;
            sr = (int64_t)(ux * uy);
            break;
        case '/':
            if (uy == 0) {
                cc_fail("division by zero");
                return uns ? num_ull(0) : num_ll(0);
            }
            if (uns) {
                r = cc_udivmod64(ux, uy, 0);
                sr = (int64_t)r;
            } else {
                if (sx == (-9223372036854775807LL - 1) && sy == -1) {
                    cc_fail("integer division overflow");
                    return num_ll(0);
                }
                sr = cc_sdiv64(sx, sy);
                r = (uint64_t)sr;
            }
            break;
        case '%':
            if (uy == 0) {
                cc_fail("division by zero");
                return uns ? num_ull(0) : num_ll(0);
            }
            if (uns) {
                r = cc_udivmod64(ux, uy, &r);
                sr = (int64_t)r;
            } else {
                if (sx == (-9223372036854775807LL - 1) && sy == -1) {
                    cc_fail("integer division overflow");
                    return num_ll(0);
                }
                sr = cc_smod64(sx, sy);
                r = (uint64_t)sr;
            }
            break;
        case '&':
            r = ux & uy;
            sr = (int64_t)r;
            break;
        case '|':
            r = ux | uy;
            sr = (int64_t)r;
            break;
        case '^':
            r = ux ^ uy;
            sr = (int64_t)r;
            break;
        case 'L':
            r = ux << (unsigned)(uy & 63);
            sr = (int64_t)r;
            break;
        case 'R':
            if (uns) {
                r = ux >> (unsigned)(uy & 63);
                sr = (int64_t)r;
            } else {
                sr = sx >> (unsigned)(uy & 63);
                r = (uint64_t)sr;
            }
            break;
        default:
            s = 0;
            break;
        }
        if (s) {
            return uns ? num_ull(r) : num_ll(sr);
        }
    }
    {
        int32_t ix = num_to_int(x);
        int32_t iy = num_to_int(y);
        int uns = x.uns || y.uns;
        uint32_t ux = (uint32_t)ix;
        uint32_t uy = (uint32_t)iy;

        switch (op) {
        case '+':
            return uns ? num_uint(ux + uy) : num_int(ix + iy);
        case '-':
            return uns ? num_uint(ux - uy) : num_int(ix - iy);
        case '*':
            return uns ? num_uint(ux * uy) : num_int(ix * iy);
        case '/':
            if (uns) {
                if (uy == 0) {
                    cc_fail("division by zero");
                    return num_uint(0);
                }
                return num_uint(ux / uy);
            }
            if (iy == 0) {
                cc_fail("division by zero");
                return num_int(0);
            }
            if (ix == (int32_t)0x80000000 && iy == -1) {
                cc_fail("integer division overflow");
                return num_int(0);
            }
            return num_int(ix / iy);
        case '%':
            if (uns) {
                if (uy == 0) {
                    cc_fail("division by zero");
                    return num_uint(0);
                }
                return num_uint(ux % uy);
            }
            if (iy == 0) {
                cc_fail("division by zero");
                return num_int(0);
            }
            if (ix == (int32_t)0x80000000 && iy == -1) {
                cc_fail("integer division overflow");
                return num_int(0);
            }
            return num_int(ix % iy);
        case '&':
            return uns ? num_uint(ux & uy) : num_int(ix & iy);
        case '|':
            return uns ? num_uint(ux | uy) : num_int(ix | iy);
        case '^':
            return uns ? num_uint(ux ^ uy) : num_int(ix ^ iy);
        case 'L':
            return uns ? num_uint(ux << (uy & 31))
                       : num_int(ix << (iy & 31));
        case 'R':
            return uns ? num_uint(ux >> (uy & 31))
                       : num_int(ix >> (iy & 31));
        default:
            break;
        }
    }
    cc_fail("bad operator");
    return num_int(0);
}

/* ---- small libm, written in C so the kernel needs no libm ---------- */
static double m_fabs(double x)
{
    return x < 0.0 ? -x : x;
}

static double m_sqrt(double x)
{
    double g, prev;
    int i;

    if (x <= 0.0) {
        return 0.0;
    }
    g = x > 1.0 ? x : 1.0;
    for (i = 0; i < 40; i++) {
        prev = g;
        g = 0.5 * (g + x / g);
        if (g == prev) {
            break;
        }
    }
    return g;
}

static double m_floor(double x)
{
    int i = (int)x;

    return x < (double)i ? (double)(i - 1) : (double)i;
}

static double m_ceil(double x)
{
    int i = (int)x;

    return x > (double)i ? (double)(i + 1) : (double)i;
}

static double m_exp(double x)
{
    double sum = 1.0, term = 1.0;
    int i;

    if (x < -20.0) {
        return 0.0;
    }
    for (i = 1; i < 40; i++) {
        term *= x / (double)i;
        sum += term;
        if (m_fabs(term) < 1e-14) {
            break;
        }
    }
    return sum;
}

static double m_log(double x)
{
    double z, sum, term;
    int i;

    if (x <= 0.0) {
        return 0.0;
    }
    z = (x - 1.0) / (x + 1.0);
    sum = 0.0;
    term = z;
    for (i = 1; i < 40; i += 2) {
        sum += term / (double)i;
        term *= z * z;
    }
    return 2.0 * sum;
}

static double m_pow(double x, double y)
{
    int iy = (int)y;

    if ((double)iy == y) {
        double r = 1.0;
        int n = iy;
        int neg = 0;
        int i;

        if (n < 0) {
            neg = 1;
            n = -n;
        }
        for (i = 0; i < n; i++) {
            r *= x;
        }
        return neg ? 1.0 / r : r;
    }
    return m_exp(y * m_log(x));
}

static double m_sin(double x)
{
    const double pi = 3.14159265358979323846;
    double sum, term;
    int i;

    while (x > pi) {
        x -= 2.0 * pi;
    }
    while (x < -pi) {
        x += 2.0 * pi;
    }
    sum = 0.0;
    term = x;
    for (i = 1; i < 30; i += 2) {
        sum += term;
        term *= -x * x / (double)((i + 1) * (i + 2));
    }
    return sum;
}

static double m_cos(double x)
{
    const double pi = 3.14159265358979323846;
    double sum, term;
    int i;

    while (x > pi) {
        x -= 2.0 * pi;
    }
    while (x < -pi) {
        x += 2.0 * pi;
    }
    sum = 1.0;
    term = 1.0;
    for (i = 1; i < 30; i += 2) {
        term *= -x * x / (double)(i * (i + 1));
        sum += term;
    }
    return sum;
}

/* ---- string / memory / conversion builtins --------------------------- */

/* A C string lives either in a cc_mem buffer (NUM_PTR) or in the literal
   table (NUM_STR).  This returns a directly usable pointer for both. */
static const char *cc_cstr(Num n)
{
    if (n.kind == NUM_PTR) {
        return (const char *)(cc_mem + (int)n.d);
    }
    if (n.kind == NUM_STR) {
        int idx = (int)n.d;

        return strings[idx >= 0 && idx < CC_MAX_STRINGS ? idx : 0];
    }
    return "";
}

static int cc_strlen_num(Num n)
{
    const char *s = cc_cstr(n);
    int k = 0;

    while (s[k] != 0) {
        k++;
    }
    return k;
}

static Num b_strcpy(int nargs, const Num *a)
{
    char *dst;
    const char *src;
    int i = 0;

    if (nargs < 2 || a[0].kind != NUM_PTR) {
        return num_int(0);
    }
    dst = (char *)(cc_mem + (int)a[0].d);
    src = cc_cstr(a[1]);
    do {
        dst[i] = src[i];
    } while (src[i] != 0 && ++i);
    return a[0];
}

static Num b_strncpy(int nargs, const Num *a)
{
    char *dst;
    const char *src;
    int n;
    int i;

    if (nargs < 3 || a[0].kind != NUM_PTR) {
        return num_int(0);
    }
    dst = (char *)(cc_mem + (int)a[0].d);
    src = cc_cstr(a[1]);
    n = num_to_int(a[2]);
    for (i = 0; i < n; i++) {
        dst[i] = src[i];
        if (src[i] == 0) {
            break;
        }
    }
    for (; i < n; i++) {
        dst[i] = 0;
    }
    return a[0];
}

static Num b_strcat(int nargs, const Num *a)
{
    char *dst;
    const char *src;
    int i = 0;
    int j = 0;

    if (nargs < 2 || a[0].kind != NUM_PTR) {
        return num_int(0);
    }
    dst = (char *)(cc_mem + (int)a[0].d);
    src = cc_cstr(a[1]);
    while (dst[i] != 0) {
        i++;
    }
    do {
        dst[i + j] = src[j];
    } while (src[j] != 0 && ++j);
    return a[0];
}

static Num b_strncat(int nargs, const Num *a)
{
    char *dst;
    const char *src;
    int n;
    int i = 0;
    int j = 0;

    if (nargs < 3 || a[0].kind != NUM_PTR) {
        return num_int(0);
    }
    dst = (char *)(cc_mem + (int)a[0].d);
    src = cc_cstr(a[1]);
    n = num_to_int(a[2]);
    while (dst[i] != 0) {
        i++;
    }
    while (j < n && src[j] != 0) {
        dst[i + j] = src[j];
        j++;
    }
    dst[i + j] = 0;
    return a[0];
}

static Num b_strcmp(int nargs, const Num *a)
{
    const char *s1;
    const char *s2;

    if (nargs < 2) {
        return num_int(0);
    }
    s1 = cc_cstr(a[0]);
    s2 = cc_cstr(a[1]);
    while (*s1 != 0 && *s1 == *s2) {
        s1++;
        s2++;
    }
    return num_int((int)(unsigned char)*s1 - (int)(unsigned char)*s2);
}

static Num b_strncmp(int nargs, const Num *a)
{
    const char *s1;
    const char *s2;
    int n;
    int i;

    if (nargs < 3) {
        return num_int(0);
    }
    s1 = cc_cstr(a[0]);
    s2 = cc_cstr(a[1]);
    n = num_to_int(a[2]);
    for (i = 0; i < n; i++) {
        if (s1[i] != s2[i]) {
            return num_int((int)(unsigned char)s1[i] -
                           (int)(unsigned char)s2[i]);
        }
        if (s1[i] == 0) {
            break;
        }
    }
    return num_int(0);
}

static Num b_strchr(int nargs, const Num *a)
{
    const char *s;
    int c;
    int i;
    int base;

    if (nargs < 2) {
        return num_int(0);
    }
    c = num_to_int(a[1]) & 0xff;

    if (a[0].kind == NUM_PTR) {
        base = (int)a[0].d;
        if (base <= 0) {
            return num_int(0);       /* NULL / invalid pointer */
        }
        s = (const char *)(cc_mem + base);
    } else if (a[0].kind == NUM_STR) {
        /* A literal lives in the strings table, outside cc_mem.  Copy it into
         * the heap so the returned pointer is dereferenceable by cc code.
         * The heap is reset on every cc run, so the copy needs no free. */
        const char *lit = cc_cstr(a[0]);
        int len = 0;
        int h;

        while (lit[len] != 0) {
            len++;
        }
        h = heap_alloc(len + 1);
        if (h == 0) {
            return num_int(0);
        }
        memcpy(cc_mem + h, lit, len + 1);
        base = h;
        s = (const char *)(cc_mem + h);
    } else {
        return num_int(0);
    }

    for (i = 0; ; i++) {
        if ((unsigned char)s[i] == c) {
            return num_ptr(base + i);
        }
        if (s[i] == 0) {
            break;
        }
    }
    return num_int(0);
}

static Num b_memcpy(int nargs, const Num *a)
{
    void *dst;
    const void *src;
    int n;

    if (nargs < 3 || a[0].kind != NUM_PTR) {
        return num_int(0);
    }
    dst = cc_mem + (int)a[0].d;
    src = cc_cstr(a[1]);
    n = num_to_int(a[2]);
    memcpy(dst, src, n);
    return a[0];
}

static Num b_memmove(int nargs, const Num *a)
{
    unsigned char *dst;
    const unsigned char *src;
    int n;
    int i;

    if (nargs < 3 || a[0].kind != NUM_PTR) {
        return num_int(0);
    }
    dst = cc_mem + (int)a[0].d;
    src = (const unsigned char *)cc_cstr(a[1]);
    n = num_to_int(a[2]);
    if (dst < src) {
        for (i = 0; i < n; i++) {
            dst[i] = src[i];
        }
    } else {
        for (i = n - 1; i >= 0; i--) {
            dst[i] = src[i];
        }
    }
    return a[0];
}

static Num b_memset(int nargs, const Num *a)
{
    unsigned char *p;
    int c;
    int n;
    int i;

    if (nargs < 3 || a[0].kind != NUM_PTR) {
        return num_int(0);
    }
    p = cc_mem + (int)a[0].d;
    c = num_to_int(a[1]) & 0xff;
    n = num_to_int(a[2]);
    for (i = 0; i < n; i++) {
        p[i] = (unsigned char)c;
    }
    return a[0];
}

static Num b_memcmp(int nargs, const Num *a)
{
    const unsigned char *p;
    const unsigned char *q;
    int n;
    int i;

    if (nargs < 3) {
        return num_int(0);
    }
    p = (const unsigned char *)cc_cstr(a[0]);
    q = (const unsigned char *)cc_cstr(a[1]);
    n = num_to_int(a[2]);
    for (i = 0; i < n; i++) {
        if (p[i] != q[i]) {
            return num_int((int)p[i] - (int)q[i]);
        }
    }
    return num_int(0);
}

static int cc_atoi_num(Num n)
{
    const char *s = cc_cstr(n);
    int sign = 1;
    int v = 0;

    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
        s++;
    }
    if (*s == '-') {
        sign = -1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        s++;
    }
    return sign * v;
}

static double cc_atof_num(Num n)
{
    const char *s = cc_cstr(n);
    int sign = 1;
    double v = 0.0;
    double scale = 1.0;
    int esign = 1;
    int ev = 0;
    int i;

    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
        s++;
    }
    if (*s == '-') {
        sign = -1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10.0 + (*s - '0');
        s++;
    }
    if (*s == '.') {
        s++;
        while (*s >= '0' && *s <= '9') {
            v = v * 10.0 + (*s - '0');
            scale *= 0.1;
            s++;
        }
    }
    v *= scale;
    if (*s == 'e' || *s == 'E') {
        s++;
        if (*s == '-') {
            esign = -1;
            s++;
        } else if (*s == '+') {
            s++;
        }
        while (*s >= '0' && *s <= '9') {
            ev = ev * 10 + (*s - '0');
            s++;
        }
        for (i = 0; i < ev; i++) {
            v *= esign > 0 ? 10.0 : 0.1;
        }
    }
    return (double)sign * v;
}

static unsigned int cc_rand_seed = 1;

static Num b_rand(void)
{
    cc_rand_seed = cc_rand_seed * 1103515245u + 12345u;
    return num_int((int)((cc_rand_seed >> 16) & 0x7fff));
}

static Num b_calloc(int nargs, const Num *a)
{
    int n;
    int sz;
    int total;
    int p;

    if (nargs < 2) {
        return num_int(0);
    }
    n = num_to_int(a[0]);
    sz = num_to_int(a[1]);
    total = n * sz;
    if (total <= 0) {
        total = 1;
    }
    p = heap_alloc(total);
    if (p != 0) {
        memset(cc_mem + p, 0, total);
    }
    return p ? num_ptr(p) : num_int(0);
}

static Num b_realloc(int nargs, const Num *a)
{
    int old;
    int newsz;
    int np;
    int copy;
    HeapHdr h;

    if (nargs < 2) {
        return num_int(0);
    }
    old = num_to_int(a[0]);
    newsz = num_to_int(a[1]);
    if (newsz <= 0) {
        newsz = 1;
    }
    if (old == 0) {
        np = heap_alloc(newsz);
        return np ? num_ptr(np) : num_int(0);
    }
    memcpy(&h, cc_mem + old - (int)sizeof(HeapHdr), sizeof(h));
    copy = h.size < newsz ? h.size : newsz;
    np = heap_alloc(newsz);
    if (np != 0 && copy > 0) {
        memcpy(cc_mem + np, cc_mem + old, copy);
    }
    heap_free(old);
    return np ? num_ptr(np) : num_int(0);
}

/* Render a printf-style call into a caller buffer (sprintf/snprintf). */
static int cc_format_to(char *buf, int cap, int nfmt, const Num *fmt_args)
{
    int written;

    if (cap <= 0) {
        return 0;
    }
    cc_out_buf = buf;
    cc_out_pos = 0;
    cc_out_cap = cap;
    do_printf(nfmt, fmt_args);
    written = cc_out_pos;
    if (written < cap) {
        buf[written] = 0;
    } else {
        buf[cap - 1] = 0;
        written = cap - 1;
    }
    cc_out_buf = 0;
    return written;
}

/* ---- FAT12 file I/O exposed to cc programs --------------------------- */

#define CC_MAX_FILES 8

typedef struct {
    int used;
    int writing;
    int eof;
    uint32_t dir;
    char name[16];
    uint32_t size;
    uint32_t pos;
    FatWriter w;
} CcFile;

static CcFile cc_files[CC_MAX_FILES];

static CcFile *cc_file_get(int fp)
{
    int slot = fp - 1;

    if (slot < 0 || slot >= CC_MAX_FILES || !cc_files[slot].used) {
        return 0;
    }
    return &cc_files[slot];
}

/* Close every open file at the end of a cc run so a streaming writer is
   never left half-written on disk. */
static void cc_files_close_all(void)
{
    int i;

    for (i = 0; i < CC_MAX_FILES; i++) {
        if (cc_files[i].used && cc_files[i].writing) {
            fat_writer_close(&cc_files[i].w, 1);
        }
        cc_files[i].used = 0;
    }
}

static Num b_fopen(int nargs, const Num *a)
{
    const char *path;
    const char *mode;
    CcFile *f;
    int slot;
    FatDirEntry entry;
    uint32_t index;
    int writing;
    int i;

    if (nargs < 2) {
        return num_int(0);
    }
    path = cc_cstr(a[0]);
    mode = cc_cstr(a[1]);
    if (path[0] == 0) {
        return num_int(0);
    }

    for (slot = 0; slot < CC_MAX_FILES; slot++) {
        if (!cc_files[slot].used) {
            break;
        }
    }
    if (slot >= CC_MAX_FILES) {
        return num_int(0);
    }
    f = &cc_files[slot];
    memset(f, 0, sizeof(*f));
    f->dir = fat_current()->current_directory;
    for (i = 0; i < 15 && path[i] != 0; i++) {
        f->name[i] = path[i];
    }
    f->name[i] = 0;

    writing = (mode[0] == 'w' || mode[0] == 'a');
    if (!writing) {
        if (fat_find_entry(f->dir, f->name, &entry, &index) != 0) {
            return num_int(0);
        }
        if (entry.attributes & FAT_ATTR_DIRECTORY) {
            return num_int(0);
        }
        f->used = 1;
        f->writing = 0;
        f->size = entry.file_size;
        f->pos = 0;
        f->eof = 0;
    } else {
        int append = (mode[0] == 'a');

        if (append) {
            if (fat_writer_open_append(f->dir, f->name, &f->w) != 0) {
                return num_int(0);
            }
        } else {
            if (fat_writer_open(f->dir, f->name, &f->w) != 0) {
                return num_int(0);
            }
        }
        f->used = 1;
        f->writing = 1;
        f->size = append ? f->w.written : 0;
        f->pos = append ? f->w.written : 0;
        f->eof = 0;
    }
    return num_int(slot + 1);
}

static Num b_fclose(int nargs, const Num *a)
{
    CcFile *f;

    if (nargs < 1) {
        return num_int(-1);
    }
    f = cc_file_get(num_to_int(a[0]));
    if (!f) {
        return num_int(-1);
    }
    if (f->writing) {
        fat_writer_close(&f->w, 1);
    }
    f->used = 0;
    return num_int(0);
}

static Num b_fread(int nargs, const Num *a)
{
    CcFile *f;
    int size;
    int nmemb;
    int want;
    int got;
    uint8_t *dst;
    int rc;

    if (nargs < 4) {
        return num_int(0);
    }
    f = cc_file_get(num_to_int(a[3]));
    if (!f || f->writing) {
        return num_int(0);
    }
    size = num_to_int(a[1]);
    nmemb = num_to_int(a[2]);
    if (size <= 0 || nmemb <= 0) {
        return num_int(0);
    }
    want = size * nmemb;
    if ((uint32_t)f->pos >= f->size) {
        f->eof = 1;
        return num_int(0);
    }
    if ((uint32_t)want > f->size - f->pos) {
        want = (int)(f->size - f->pos);
    }
    dst = cc_mem + (int)a[0].d;
    rc = fat_read_file_at(f->dir, f->name, f->pos, dst, (uint32_t)want);
    if (rc != 0) {
        return num_int(0);
    }
    f->pos += (uint32_t)want;
    if (f->pos >= f->size) {
        f->eof = 1;
    }
    got = want / size;
    return num_int(got);
}

static Num b_fwrite(int nargs, const Num *a)
{
    CcFile *f;
    int size;
    int nmemb;
    int want;
    const uint8_t *src;

    if (nargs < 4) {
        return num_int(0);
    }
    f = cc_file_get(num_to_int(a[3]));
    if (!f || !f->writing) {
        return num_int(0);
    }
    size = num_to_int(a[1]);
    nmemb = num_to_int(a[2]);
    if (size <= 0 || nmemb <= 0) {
        return num_int(0);
    }
    want = size * nmemb;
    src = cc_mem + (int)a[0].d;
    if (fat_writer_write(&f->w, src, (uint32_t)want) != 0) {
        return num_int(0);
    }
    f->pos += (uint32_t)want;
    f->size += (uint32_t)want;
    return num_int(nmemb);
}

static Num b_fgets(int nargs, const Num *a)
{
    CcFile *f;
    char *out;
    int n;
    int i = 0;
    char ch;

    if (nargs < 3) {
        return num_int(0);
    }
    f = cc_file_get(num_to_int(a[2]));
    if (!f || f->writing) {
        return num_int(0);
    }
    out = (char *)(cc_mem + (int)a[0].d);
    n = num_to_int(a[1]);
    if (n <= 1) {
        return num_int(0);
    }
    while (i < n - 1) {
        int rc;

        if ((uint32_t)f->pos >= f->size) {
            f->eof = 1;
            break;
        }
        rc = fat_read_file_at(f->dir, f->name, f->pos, &ch, 1);
        if (rc != 0) {
            break;
        }
        f->pos++;
        out[i++] = ch;
        if (ch == '\n') {
            break;
        }
    }
    if (i == 0) {
        return num_int(0);
    }
    out[i] = 0;
    return a[0];
}

static Num b_fputs(int nargs, const Num *a)
{
    CcFile *f;
    const char *s;
    int len;

    if (nargs < 2) {
        return num_int(-1);
    }
    f = cc_file_get(num_to_int(a[1]));
    if (!f || !f->writing) {
        return num_int(-1);
    }
    s = cc_cstr(a[0]);
    len = cc_strlen_num(a[0]);
    if (fat_writer_write(&f->w, s, (uint32_t)len) != 0) {
        return num_int(-1);
    }
    f->pos += (uint32_t)len;
    f->size += (uint32_t)len;
    return num_int(0);
}

static Num b_fputc(int nargs, const Num *a)
{
    CcFile *f;
    unsigned char c;

    if (nargs < 2) {
        return num_int(-1);
    }
    f = cc_file_get(num_to_int(a[1]));
    if (!f || !f->writing) {
        return num_int(-1);
    }
    c = (unsigned char)(num_to_int(a[0]) & 0xff);
    if (fat_writer_write(&f->w, &c, 1) != 0) {
        return num_int(-1);
    }
    f->pos++;
    f->size++;
    return num_int((int)c);
}

static Num b_feof(int nargs, const Num *a)
{
    CcFile *f;

    if (nargs < 1) {
        return num_int(0);
    }
    f = cc_file_get(num_to_int(a[0]));
    if (!f) {
        return num_int(1);
    }
    return num_int(f->eof || f->pos >= f->size);
}

static Num b_ftell(int nargs, const Num *a)
{
    CcFile *f;

    if (nargs < 1) {
        return num_int(-1);
    }
    f = cc_file_get(num_to_int(a[0]));
    return f ? num_int((int)f->pos) : num_int(-1);
}

static Num b_fseek(int nargs, const Num *a)
{
    CcFile *f;
    int off;
    int whence;
    int64_t target;

    if (nargs < 3) {
        return num_int(-1);
    }
    f = cc_file_get(num_to_int(a[0]));
    if (!f || f->writing) {
        return num_int(-1);
    }
    off = num_to_int(a[1]);
    whence = num_to_int(a[2]);
    if (whence == 0) {
        target = (int64_t)off;
    } else if (whence == 1) {
        target = (int64_t)f->pos + off;
    } else {
        target = (int64_t)f->size + off;
    }
    if (target < 0 || target > (int64_t)f->size) {
        return num_int(-1);
    }
    f->pos = (uint32_t)target;
    f->eof = 0;
    return num_int(0);
}

static Num cc_ptr_into(Num src, int off)
{
    if (src.kind == NUM_PTR) {
        return num_ptr((int)src.d + off);
    }
    if (src.kind == NUM_STR) {
        const char *lit = cc_cstr(src);
        int len = 0;
        int h;
        while (lit[len] != 0) len++;
        h = heap_alloc(len + 1);
        if (h == 0) return num_int(0);
        memcpy(cc_mem + h, lit, (size_t)(len + 1));
        return num_ptr(h + off);
    }
    return num_int(0);
}

static int cc_mem_at(Num n, int off)
{
    if (n.kind != NUM_PTR) return -1;
    return (int)n.d + off;
}

static int32_t cc_load_i32(int addr)
{
    int32_t v = 0;
    memcpy(&v, cc_mem + addr, 4);
    return v;
}

static void cc_store_i32(int addr, int32_t v)
{
    memcpy(cc_mem + addr, &v, 4);
}

static int cc_isdigit_char(int c) { return c >= '0' && c <= '9'; }
static int cc_isalpha_char(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
static int cc_isalnum_char(int c) { return cc_isalpha_char(c) || cc_isdigit_char(c); }
static int cc_isspace_char(int c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}
static int cc_digit_val(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return 99;
}

/* Parse an integer string.  Returns via out sign * value and end offset. */
static int cc_parse_int_str(const char *s, int base_in, int64_t *out,
                            int *endoff, int *is_neg)
{
    int p = 0;
    int neg = 0;
    int base = base_in;
    uint64_t v = 0;
    int any = 0;
    while (cc_isspace_char((unsigned char)s[p])) p++;
    if (s[p] == '+' || s[p] == '-') {
        neg = (s[p] == '-');
        p++;
    }
    if ((base == 0 || base == 16) && s[p] == '0' &&
        (s[p+1] == 'x' || s[p+1] == 'X') && cc_digit_val(s[p+2]) < 16) {
        base = 16;
        p += 2;
    } else if (base == 0) {
        if (s[p] == '0') base = 8;
        else base = 10;
    } else if (base == 16 && s[p] == '0' && (s[p+1] == 'x' || s[p+1] == 'X')) {
        p += 2;
    } else if (base == 2 && s[p] == '0' && (s[p+1] == 'b' || s[p+1] == 'B')) {
        p += 2;
    }
    while (s[p] != 0) {
        int d = cc_digit_val((unsigned char)s[p]);
        if (s[p] == '\'') { p++; continue; }
        if (d >= base) break;
        v = v * (uint64_t)base + (uint64_t)d;
        any = 1;
        p++;
    }
    if (!any) p = 0;
    if (out) *out = neg ? -(int64_t)v : (int64_t)v;
    if (endoff) *endoff = p;
    if (is_neg) *is_neg = neg;
    return any;
}

static double cc_parse_double_str(const char *s, int *endoff)
{
    int p = 0;
    int neg = 0;
    double v = 0.0;
    double scale = 0.1;
    int any = 0;
    int exp = 0;
    int eneg = 0;
    while (cc_isspace_char((unsigned char)s[p])) p++;
    if (s[p] == '+' || s[p] == '-') { neg = (s[p] == '-'); p++; }
    if (s[p] == '0' && (s[p+1] == 'x' || s[p+1] == 'X')) {
        int q = p + 2;
        double hv = 0.0, hf = 0.0625;
        int hany = 0, hexp = 0, heneg = 0;
        while (1) {
            int d;
            char c2 = s[q];
            if (c2 >= '0' && c2 <= '9') d = c2 - '0';
            else if (c2 >= 'a' && c2 <= 'f') d = c2 - 'a' + 10;
            else if (c2 >= 'A' && c2 <= 'F') d = c2 - 'A' + 10;
            else break;
            hv = hv * 16.0 + d; hany = 1; q++;
        }
        if (s[q] == '.') {
            q++;
            while (1) {
                int d; char c2 = s[q];
                if (c2 >= '0' && c2 <= '9') d = c2 - '0';
                else if (c2 >= 'a' && c2 <= 'f') d = c2 - 'a' + 10;
                else if (c2 >= 'A' && c2 <= 'F') d = c2 - 'A' + 10;
                else break;
                hv += d * hf; hf /= 16.0; hany = 1; q++;
            }
        }
        if (hany && (s[q] == 'p' || s[q] == 'P')) {
            int qq = q + 1;
            if (s[qq] == '+' || s[qq] == '-') { heneg = (s[qq] == '-'); qq++; }
            if (cc_isdigit_char((unsigned char)s[qq])) {
                int ev = 0;
                while (cc_isdigit_char((unsigned char)s[qq])) { ev = ev * 10 + (s[qq] - '0'); qq++; }
                hexp = heneg ? -ev : ev;
                q = qq;
            }
        }
        if (hany) {
            while (hexp > 0) { hv *= 2.0; hexp--; }
            while (hexp < 0) { hv /= 2.0; hexp++; }
            if (endoff) *endoff = q;
            return neg ? -hv : hv;
        }
    }
    while (cc_isdigit_char((unsigned char)s[p]) || s[p] == '\'') {
        if (s[p] != '\'') { v = v * 10.0 + (double)(s[p] - '0'); any = 1; }
        p++;
    }
    if (s[p] == '.') {
        p++;
        while (cc_isdigit_char((unsigned char)s[p]) || s[p] == '\'') {
            if (s[p] != '\'') {
                v += (double)(s[p] - '0') * scale;
                scale *= 0.1;
                any = 1;
            }
            p++;
        }
    }
    if (s[p] == 'e' || s[p] == 'E') {
        int q = p + 1;
        if (s[q] == '+' || s[q] == '-') { eneg = (s[q] == '-'); q++; }
        if (cc_isdigit_char((unsigned char)s[q])) {
            int ev = 0;
            while (cc_isdigit_char((unsigned char)s[q])) {
                ev = ev * 10 + (s[q] - '0');
                q++;
            }
            exp = eneg ? -ev : ev;
            p = q;
        }
    }
    while (exp > 0) { v *= 10.0; exp--; }
    while (exp < 0) { v /= 10.0; exp++; }
    if (endoff) *endoff = any ? p : 0;
    return neg ? -v : v;
}

static double m_atan(double x)
{
    double sum, term, x2;
    int i;
    int neg = 0;
    if (x < 0) { x = -x; neg = 1; }
    if (x > 1.0) {
        double r = 1.57079632679489661923 - m_atan(1.0 / x);
        return neg ? -r : r;
    }
    sum = 0.0; term = x; x2 = x * x;
    for (i = 1; i < 41; i += 2) {
        sum += ((i / 2) & 1) ? -term / (double)i : term / (double)i;
        term *= x2;
        if (term < 1e-16) break;
    }
    return neg ? -sum : sum;
}

static double m_atan2(double y, double x)
{
    double pi = 3.14159265358979323846;
    if (x > 0) return m_atan(y / x);
    if (x < 0 && y >= 0) return m_atan(y / x) + pi;
    if (x < 0 && y < 0) return m_atan(y / x) - pi;
    if (x == 0 && y > 0) return pi / 2;
    if (x == 0 && y < 0) return -pi / 2;
    return 0.0;
}

static double m_asin(double x)
{
    if (x >= 1.0) return 1.57079632679489661923;
    if (x <= -1.0) return -1.57079632679489661923;
    return m_atan2(x, m_sqrt(1.0 - x * x));
}
static double m_acos(double x) { return 1.57079632679489661923 - m_asin(x); }
static double m_tan(double x) { double c = m_cos(x); return c == 0 ? 0.0 : m_sin(x) / c; }
static double m_sinh(double x) { double e = m_exp(x); return (e - 1.0 / e) / 2.0; }
static double m_cosh(double x) { double e = m_exp(x); return (e + 1.0 / e) / 2.0; }
static double m_tanh(double x) { double e = m_exp(2.0 * x); return (e - 1.0) / (e + 1.0); }
static double m_log10(double x) { return m_log(x) / 2.30258509299404568402; }
static double m_log2(double x) { return m_log(x) / 0.69314718055994530942; }
static double m_exp2(double x) { return m_exp(x * 0.69314718055994530942); }
static double m_trunc(double x) { return x >= 0 ? m_floor(x) : m_ceil(x); }
static double m_round(double x) { return x >= 0 ? m_floor(x + 0.5) : m_ceil(x - 0.5); }
static double m_fmod(double x, double y)
{
    if (y == 0) return 0.0;
    return x - m_trunc(x / y) * y;
}
static double m_cbrt(double x)
{
    if (x < 0) return -m_pow(-x, 1.0 / 3.0);
    return m_pow(x, 1.0 / 3.0);
}
static double m_hypot(double x, double y) { return m_sqrt(x * x + y * y); }

static Num cc_make_div_result(int32_t q, int32_t r, int llong)
{
    int a = heap_alloc(llong ? 16 : 8);
    if (a == 0) return num_int(0);
    if (llong) {
        int64_t qq = q, rr = r;
        memcpy(cc_mem + a, &qq, 8);
        memcpy(cc_mem + a + 8, &rr, 8);
    } else {
        memcpy(cc_mem + a, &q, 4);
        memcpy(cc_mem + a + 4, &r, 4);
    }
    return num_struct(a);
}

static int cc_fn_index(Num n)
{
    int v = (int)n.i;
    if (n.kind != NUM_PTR) v = (int)n.d;
    return v - 1;
}

static Num call_function(const char *name, int nargs, const Num *args)
{
    int index;

    if (strcmp(name, "__builtin_va_start") == 0) {
        int apaddr;
        int base;
        if (nargs < 1 || depth <= 0) return num_int(0);
        apaddr = (int)args[0].d;
        base = va_frame_base[depth - 1];
        memcpy(cc_mem + apaddr, &base, 4);
        return num_int(0);
    }
    if (strcmp(name, "__builtin_va_arg") == 0) {
        int apaddr;
        int cur = 0;
        int base;
        if (nargs < 1 || depth <= 0) return num_ptr(0);
        apaddr = (int)args[0].d;
        memcpy(&cur, cc_mem + apaddr, 4);
        if (cur == 0) {
            cc_fail("va_arg on empty va_list");
            return num_ptr(0);
        }
        base = va_frame_base[depth - 1];
        {
            int used = (cur - base) / 8;
            int next = cur + 8;
            if (base == 0 || used < 0 || used >= va_frame_count[depth - 1]) {
                cc_fail("va_arg past end of arguments");
                return num_ptr(0);
            }
            memcpy(cc_mem + apaddr, &next, 4);
        }
        return num_ptr(cur);
    }
    if (strcmp(name, "printf") == 0) {
        do_printf(nargs, args);
        return num_int(0);
    }
    if (strcmp(name, "fprintf") == 0) {
        if (nargs >= 2) {
            do_printf(nargs - 1, args + 1);
        }
        return num_int(0);
    }
    if (strcmp(name, "putchar") == 0) {
        int32_t c = nargs > 0 ? num_to_int(args[0]) : 0;

        cc_char((char)c);
        return num_int(c);
    }
    if (strcmp(name, "puts") == 0) {
        if (nargs > 0 &&
            (args[0].kind == NUM_STR || args[0].kind == NUM_PTR)) {
            cc_text(cc_cstr(args[0]));
        } else if (nargs > 0) {
            out_num(num_to_int(args[0]), 10, 0, ' ');
        }
        cc_char('\n');
        return num_int(0);
    }

    if (strcmp(name, "malloc") == 0) {
        int n = nargs > 0 ? (int)num_to_int(args[0]) : 0;
        int a = heap_alloc(n);

        return a ? num_ptr(a) : num_int(0);
    }
    if (strcmp(name, "free") == 0) {
        if (nargs > 0 && args[0].kind == NUM_PTR && (int)args[0].d != 0) {
            heap_free((int)args[0].d);
        }
        return num_int(0);
    }
    if (strcmp(name, "strlen") == 0) {
        return num_int(nargs > 0 ? cc_strlen_num(args[0]) : 0);
    }
    if (strcmp(name, "strcpy") == 0) {
        return b_strcpy(nargs, args);
    }
    if (strcmp(name, "strncpy") == 0) {
        return b_strncpy(nargs, args);
    }
    if (strcmp(name, "strcat") == 0) {
        return b_strcat(nargs, args);
    }
    if (strcmp(name, "strncat") == 0) {
        return b_strncat(nargs, args);
    }
    if (strcmp(name, "strcmp") == 0) {
        return b_strcmp(nargs, args);
    }
    if (strcmp(name, "strncmp") == 0) {
        return b_strncmp(nargs, args);
    }
    if (strcmp(name, "strchr") == 0) {
        return b_strchr(nargs, args);
    }
    if (strcmp(name, "memcpy") == 0) {
        return b_memcpy(nargs, args);
    }
    if (strcmp(name, "memmove") == 0) {
        return b_memmove(nargs, args);
    }
    if (strcmp(name, "memset") == 0) {
        return b_memset(nargs, args);
    }
    if (strcmp(name, "memcmp") == 0) {
        return b_memcmp(nargs, args);
    }
    if (strcmp(name, "atoi") == 0) {
        return num_int(nargs > 0 ? cc_atoi_num(args[0]) : 0);
    }
    if (strcmp(name, "atof") == 0) {
        return num_dbl(nargs > 0 ? cc_atof_num(args[0]) : 0.0);
    }
    if (strcmp(name, "rand") == 0) {
        return b_rand();
    }
    if (strcmp(name, "srand") == 0) {
        if (nargs > 0) {
            cc_rand_seed = (unsigned int)num_to_int(args[0]);
        }
        return num_int(0);
    }
    if (strcmp(name, "calloc") == 0) {
        return b_calloc(nargs, args);
    }
    if (strcmp(name, "realloc") == 0) {
        return b_realloc(nargs, args);
    }
    if (strcmp(name, "fopen") == 0) {
        return b_fopen(nargs, args);
    }
    if (strcmp(name, "fclose") == 0) {
        return b_fclose(nargs, args);
    }
    if (strcmp(name, "fread") == 0) {
        return b_fread(nargs, args);
    }
    if (strcmp(name, "fwrite") == 0) {
        return b_fwrite(nargs, args);
    }
    if (strcmp(name, "fgets") == 0) {
        return b_fgets(nargs, args);
    }
    if (strcmp(name, "fputs") == 0) {
        return b_fputs(nargs, args);
    }
    if (strcmp(name, "fputc") == 0) {
        return b_fputc(nargs, args);
    }
    if (strcmp(name, "feof") == 0) {
        return b_feof(nargs, args);
    }
    if (strcmp(name, "ftell") == 0) {
        return b_ftell(nargs, args);
    }
    if (strcmp(name, "fseek") == 0) {
        return b_fseek(nargs, args);
    }
    if (strcmp(name, "rewind") == 0) {
        if (nargs >= 1) {
            return b_fseek(3, (Num[]){args[0], num_int(0), num_int(0)});
        }
        return num_int(-1);
    }
    if (strcmp(name, "isdigit") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(c >= '0' && c <= '9');
    }
    if (strcmp(name, "isalpha") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'));
    }
    if (strcmp(name, "isalnum") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int((c >= '0' && c <= '9') ||
                       (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'));
    }
    if (strcmp(name, "isspace") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(c == ' ' || c == '\t' || c == '\n' ||
                       c == '\r' || c == '\f' || c == '\v');
    }
    if (strcmp(name, "isupper") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(c >= 'A' && c <= 'Z');
    }
    if (strcmp(name, "islower") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(c >= 'a' && c <= 'z');
    }
    if (strcmp(name, "isxdigit") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int((c >= '0' && c <= '9') ||
                       (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'));
    }
    if (strcmp(name, "ispunct") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(c >= 33 && c <= 126 &&
                       !((c >= '0' && c <= '9') ||
                         (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')));
    }
    if (strcmp(name, "isprint") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(c >= 32 && c <= 126);
    }
    if (strcmp(name, "isgraph") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(c >= 33 && c <= 126);
    }
    if (strcmp(name, "iscntrl") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int((c >= 0 && c < 32) || c == 127);
    }
    if (strcmp(name, "toupper") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    if (strcmp(name, "tolower") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
    if (strcmp(name, "strstr") == 0) {
        const char *hs = nargs > 1 ? cc_cstr(args[0]) : "";
        const char *nd = nargs > 1 ? cc_cstr(args[1]) : "";
        int hl = (int)strlen(hs);
        int nl = (int)strlen(nd);
        int i;
        int j;

        if (nl == 0) {
            return num_int(0);
        }
        for (i = 0; i + nl <= hl; i++) {
            for (j = 0; j < nl && hs[i + j] == nd[j]; j++) {
            }
            if (j == nl) {
                int base = static_used;
                int need = hl + 1;

                if (static_used + need > CC_STATIC_LIMIT) {
                    return num_int(0);
                }
                memcpy(cc_mem + base, hs, (size_t)need);
                static_used += need;
                return num_ptr(base + i);
            }
        }
        return num_int(0);
    }
    if (strcmp(name, "strrchr") == 0) {
        const char *hs = nargs > 1 ? cc_cstr(args[0]) : "";
        int want = nargs > 1 ? (num_to_int(args[1]) & 0xff) : 0;
        int n = 0;
        int i;
        int found = -1;

        while (hs[n] != 0) {
            n++;
        }
        for (i = 0; i <= n; i++) {
            if (((unsigned char)hs[i] & 0xff) == want) {
                found = i;
            }
        }
        if (found < 0) {
            return num_int(0);
        }
        {
            int base = static_used;
            int need = n + 1;

            if (static_used + need > CC_STATIC_LIMIT) {
                return num_int(0);
            }
            memcpy(cc_mem + base, hs, (size_t)need);
            static_used += need;
            return num_ptr(base + found);
        }
    }
    if (strcmp(name, "__mini_assert_fail") == 0) {
        char msg[96];

        strcpy(msg, "assertion failed: ");
        {
            const char *expr = nargs > 0 ? cc_cstr(args[0]) : "";
            int k = (int)strlen(msg);
            int j = 0;

            while (expr[j] != 0 && k < (int)sizeof(msg) - 1) {
                msg[k++] = expr[j++];
            }
            msg[k] = 0;
        }
        cc_fail(msg);
        return num_int(0);
    }
    if (strcmp(name, "sscanf") == 0) {
        const char *src = cc_cstr(args[0]);
        const char *fmt = cc_cstr(args[1]);
        int argi = 2;
        int count = 0;
        while (*fmt) {
            if (*fmt == ' ') {
                while (*src == ' ' || *src == '\t' || *src == '\n' || *src == '\r') src++;
                fmt++;
                continue;
            }
            if (*fmt != '%') {
                if (*src != *fmt) break;
                src++; fmt++;
                continue;
            }
            fmt++;
            if (*fmt == '%') { if (*src != '%') break; src++; fmt++; continue; }
            {
                int lng = 0, wid = 0;
                char conv;
                char numbuf[64];
                int ni = 0;
                while (*fmt == 'l' || *fmt == 'h') { if (*fmt == 'l') lng++; fmt++; }
                while (*fmt >= '0' && *fmt <= '9') { wid = wid * 10 + (*fmt - '0'); fmt++; }
                conv = *fmt;
                if (!conv) break;
                fmt++;
                if (conv != 'c' && conv != '[') {
                    while (*src == ' ' || *src == '\t' || *src == '\n' || *src == '\r') src++;
                }
                if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o') {
                    int base = (conv == 'x' || conv == 'X') ? 16 : (conv == 'o' ? 8 : 10);
                    int neg = 0;
                    int64_t v = 0;
                    int any = 0;
                    if (*src == '+' || *src == '-') { neg = (*src == '-'); src++; }
                    if (base == 0) base = 10;
                    if (conv == 'i' && *src == '0') { base = 8; if (src[1] == 'x' || src[1] == 'X') { base = 16; src += 2; } }
                    if (base == 16 && *src == '0' && (src[1] == 'x' || src[1] == 'X')) src += 2;
                    while (*src) {
                        int d;
                        if (*src >= '0' && *src <= '9') d = *src - '0';
                        else if (*src >= 'a' && *src <= 'f') d = *src - 'a' + 10;
                        else if (*src >= 'A' && *src <= 'F') d = *src - 'A' + 10;
                        else break;
                        if (d >= base) break;
                        v = v * base + d; any = 1; src++;
                    }
                    if (!any) break;
                    if (neg) v = -v;
                    if (argi < nargs && args[argi].kind == NUM_PTR && (int)args[argi].d != 0) {
                        if (lng >= 2) { int64_t q = v; memcpy(cc_mem + (int)args[argi].d, &q, 8); }
                        else if (conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o') { uint32_t q = (uint32_t)v; memcpy(cc_mem + (int)args[argi].d, &q, 4); }
                        else { int32_t q = (int32_t)v; memcpy(cc_mem + (int)args[argi].d, &q, 4); }
                    }
                    argi++; count++;
                } else if (conv == 's') {
                    int did = 0;
                    if (argi < nargs && args[argi].kind == NUM_PTR && (int)args[argi].d != 0) {
                        char *d = (char *)(cc_mem + (int)args[argi].d);
                        while (*src && *src != ' ' && *src != '\t' && *src != '\n' && (!wid || did < wid)) { d[did++] = *src++; }
                        d[did] = 0;
                    }
                    if (wid) { int k; for (k = 0; k < wid && src[k]; k++) src++; }
                    else { while (*src && *src != ' ' && *src != '\t' && *src != '\n') src++; }
                    argi++; count++;
                } else if (conv == 'c') {
                    if (argi < nargs && args[argi].kind == NUM_PTR && (int)args[argi].d != 0) {
                        cc_mem[(int)args[argi].d] = *src;
                    }
                    src++; argi++; count++;
                } else if (conv == 'f' || conv == 'e' || conv == 'g') {
                    int eo = 0;
                    double v = cc_parse_double_str(src, &eo);
                    src += eo;
                    if (argi < nargs && args[argi].kind == NUM_PTR && (int)args[argi].d != 0) {
                        if (lng >= 1) memcpy(cc_mem + (int)args[argi].d, &v, 8);
                        else { float fv = (float)v; memcpy(cc_mem + (int)args[argi].d, &fv, 4); }
                    }
                    argi++; count++;
                } else {
                    break;
                }
                (void)numbuf; (void)ni;
            }
        }
        return num_int(count);
    }
    if (strcmp(name, "sprintf") == 0 || strcmp(name, "snprintf") == 0) {
        Num fmt_args[CC_MAX_PARAMS];
        int k;
        int cap;
        int nfmt;
        char *buf;

        if (nargs < 2 || args[0].kind != NUM_PTR) {
            return num_int(0);
        }
        buf = (char *)(cc_mem + (int)args[0].d);
        if (strcmp(name, "snprintf") == 0) {
            cap = num_to_int(args[1]);
            fmt_args[0] = args[2];
            for (k = 3; k < nargs && k - 2 < CC_MAX_PARAMS; k++) {
                fmt_args[k - 2] = args[k];
            }
            nfmt = nargs - 2;
        } else {
            cap = CC_STR_LEN * 4;
            fmt_args[0] = args[1];
            for (k = 2; k < nargs && k - 1 < CC_MAX_PARAMS; k++) {
                fmt_args[k - 1] = args[k];
            }
            nfmt = nargs - 1;
        }
        return num_int(cc_format_to(buf, cap, nfmt, fmt_args));
    }
    if (strcmp(name, "sqrt") == 0) {
        return num_dbl(m_sqrt(nargs > 0 ? args[0].d : 0.0));
    }
    if (strcmp(name, "fabs") == 0) {
        return num_dbl(m_fabs(nargs > 0 ? args[0].d : 0.0));
    }
    if (strcmp(name, "floor") == 0) {
        return num_dbl(m_floor(nargs > 0 ? args[0].d : 0.0));
    }
    if (strcmp(name, "ceil") == 0) {
        return num_dbl(m_ceil(nargs > 0 ? args[0].d : 0.0));
    }
    if (strcmp(name, "pow") == 0) {
        return num_dbl(m_pow(nargs > 0 ? args[0].d : 0.0,
                             nargs > 1 ? args[1].d : 0.0));
    }
    if (strcmp(name, "exp") == 0) {
        return num_dbl(m_exp(nargs > 0 ? args[0].d : 0.0));
    }
    if (strcmp(name, "log") == 0) {
        return num_dbl(m_log(nargs > 0 ? args[0].d : 0.0));
    }
    if (strcmp(name, "sin") == 0) {
        return num_dbl(m_sin(nargs > 0 ? args[0].d : 0.0));
    }
    if (strcmp(name, "cos") == 0) {
        return num_dbl(m_cos(nargs > 0 ? args[0].d : 0.0));
    }
    if (strcmp(name, "asinh") == 0) {
        double x = args[0].d;
        return num_dbl(m_log(x + m_sqrt(x * x + 1.0)));
    }
    if (strcmp(name, "acosh") == 0) {
        double x = args[0].d;
        return num_dbl(m_log(x + m_sqrt(x * x - 1.0)));
    }
    if (strcmp(name, "atanh") == 0) {
        double x = args[0].d;
        return num_dbl(0.5 * m_log((1.0 + x) / (1.0 - x)));
    }
    if (strcmp(name, "expm1") == 0) {
        return num_dbl(m_exp(args[0].d) - 1.0);
    }
    if (strcmp(name, "log1p") == 0) {
        return num_dbl(m_log(1.0 + args[0].d));
    }
    if (strcmp(name, "copysign") == 0 || strcmp(name, "copysignf") == 0) {
        double x = args[0].d, y = args[1].d;
        if (y < 0.0) x = -x; else x = x < 0.0 ? -x : x;
        return num_dbl(x);
    }
    if (strcmp(name, "logb") == 0 || strcmp(name, "ilogb") == 0) {
        double x = args[0].d;
        int e = 0;
        if (x < 0) x = -x;
        if (x > 0.0) {
            while (x >= 2.0) { x /= 2.0; e++; }
            while (x < 1.0) { x *= 2.0; e--; }
        }
        if (strcmp(name, "ilogb") == 0) return num_int(e);
        return num_dbl((double)e);
    }
    if (strcmp(name, "remainder") == 0 || strcmp(name, "remainderf") == 0) {
        double x = args[0].d, y = args[1].d;
        double q = x / y;
        double r = x - (q >= 0 ? (double)(int)(q + 0.5) : (double)(int)(q - 0.5)) * y;
        return num_dbl(r);
    }
    if (strcmp(name, "nan") == 0 || strcmp(name, "nanf") == 0) {
        return num_dbl(0.0 / 0.0);
    }
    if (strcmp(name, "sinhf") == 0 || strcmp(name, "coshf") == 0 ||
        strcmp(name, "tanhf") == 0 || strcmp(name, "asinf") == 0 ||
        strcmp(name, "acosf") == 0 || strcmp(name, "atanf") == 0 ||
        strcmp(name, "atan2f") == 0 || strcmp(name, "log10f") == 0 ||
        strcmp(name, "log2f") == 0 || strcmp(name, "tanf") == 0) {
        return num_dbl(0.0); /* rarely used float aliases */
    }
    if (strcmp(name, "__builtin_signbit") == 0) {
        double x = args[0].d;
        return num_int(x < 0.0 || (x == 0.0 && 1.0 / x < 0.0));
    }
    if (strcmp(name, "__builtin_fpclassify") == 0) {
        double x = args[0].d;
        if (x != x) return num_int(0);
        if (x == 1.0 / 0.0 || x == -1.0 / 0.0) return num_int(1);
        if (x == 0.0) return num_int(3);
        if (x < 1e-300 && x > -1e-300) return num_int(4);
        return num_int(2);
    }
    if (strcmp(name, "abs") == 0) {
        int32_t v = nargs > 0 ? num_to_int(args[0]) : 0;

        return num_int(v < 0 ? -v : v);
    }

    if (strcmp(name, "strspn") == 0 || strcmp(name, "strcspn") == 0) {
        const char *s1 = cc_cstr(args[0]);
        const char *s2 = cc_cstr(args[1]);
        int i = 0, want = (strcmp(name, "strspn") == 0);
        while (s1[i] && (strchr(s2, s1[i]) != 0) == want) i++;
        return num_int(i);
    }
    if (strcmp(name, "strpbrk") == 0) {
        const char *s1 = cc_cstr(args[0]);
        const char *s2 = cc_cstr(args[1]);
        int i = 0;
        while (s1[i] && strchr(s2, s1[i]) == 0) i++;
        return s1[i] ? cc_ptr_into(args[0], i) : num_int(0);
    }
    if (strcmp(name, "strdup") == 0 || strcmp(name, "strndup") == 0) {
        const char *s = cc_cstr(args[0]);
        int n = (int)strlen(s);
        int cap;
        int h;
        if (strcmp(name, "strndup") == 0 && nargs > 1) {
            int lim = num_to_int(args[1]);
            if (lim >= 0 && lim < n) n = lim;
        }
        cap = n + 1;
        h = heap_alloc(cap);
        if (h == 0) return num_int(0);
        memcpy(cc_mem + h, s, (size_t)n);
        cc_mem[h + n] = 0;
        return num_ptr(h);
    }
    if (strcmp(name, "strtok") == 0) {
        static int tok_state = 0;
        const char *del = cc_cstr(args[1]);
        int p;
        int start;
        if (args[0].kind == NUM_PTR || args[0].kind == NUM_STR) {
            Num pp = (args[0].kind == NUM_PTR) ? args[0] : cc_ptr_into(args[0], 0);
            tok_state = (int)pp.d;
        }
        if (tok_state == 0) return num_int(0);
        p = tok_state;
        while (cc_mem[p] && strchr(del, cc_mem[p]) != 0) p++;
        if (cc_mem[p] == 0) { tok_state = 0; return num_int(0); }
        start = p;
        while (cc_mem[p] && strchr(del, cc_mem[p]) == 0) p++;
        if (cc_mem[p]) { cc_mem[p] = 0; tok_state = p + 1; }
        else tok_state = 0;
        return num_ptr(start);
    }
    if (strcmp(name, "strtok_r") == 0) {
        const char *del = cc_cstr(args[1]);
        int p = 0;
        int start;
        if (nargs > 2 && args[2].kind == NUM_PTR && (int)args[2].d != 0) {
            int32_t saved = 0;
            memcpy(&saved, cc_mem + (int)args[2].d, 4);
            p = saved;
            if (args[0].kind == NUM_PTR || args[0].kind == NUM_STR) {
                Num pp = (args[0].kind == NUM_PTR) ? args[0] : cc_ptr_into(args[0], 0);
                p = (int)pp.d;
            }
            while (cc_mem[p] && strchr(del, cc_mem[p]) != 0) p++;
            if (cc_mem[p] == 0) {
                int32_t z = 0; memcpy(cc_mem + (int)args[2].d, &z, 4);
                return num_int(0);
            }
            start = p;
            while (cc_mem[p] && strchr(del, cc_mem[p]) == 0) p++;
            if (cc_mem[p]) {
                int32_t nx;
                cc_mem[p] = 0;
                nx = p + 1;
                memcpy(cc_mem + (int)args[2].d, &nx, 4);
            } else {
                int32_t z = 0; memcpy(cc_mem + (int)args[2].d, &z, 4);
            }
            return num_ptr(start);
        }
        return num_int(0);
    }
    if (strcmp(name, "strcoll") == 0) {
        const char *a = cc_cstr(args[0]);
        const char *b = cc_cstr(args[1]);
        return num_int(strcmp(a, b));
    }
    if (strcmp(name, "strxfrm") == 0) {
        int dst = (nargs > 0 && args[0].kind == NUM_PTR) ? (int)args[0].d : 0;
        const char *src = cc_cstr(args[1]);
        int n = nargs > 2 ? num_to_int(args[2]) : 0;
        int len = (int)strlen(src);
        if (dst && n > 0) {
            int cp = len < n - 1 ? len : n - 1;
            memcpy(cc_mem + dst, src, (size_t)cp);
            cc_mem[dst + cp] = 0;
        }
        return num_int(len);
    }
    if (strcmp(name, "stpcpy") == 0 || strcmp(name, "stpncpy") == 0) {
        int dst = (int)args[0].d, i = 0;
        const char *src = cc_cstr(args[1]);
        int lim = (strcmp(name, "stpncpy") == 0 && nargs > 2) ? num_to_int(args[2]) : 100000;
        while (i < lim && src[i]) { cc_mem[dst + i] = src[i]; i++; }
        if (strcmp(name, "stpncpy") == 0) {
            int end = dst + i;
            while (i < lim) { cc_mem[dst + i] = 0; i++; }
            return num_ptr(end);
        }
        cc_mem[dst + i] = 0;
        return num_ptr(dst + i);
    }
    if (strcmp(name, "memccpy") == 0) {
        int dst = (int)args[0].d;
        const char *src = cc_cstr(args[1]);
        int c = num_to_int(args[2]) & 0xff;
        int n = num_to_int(args[3]);
        int i;
        for (i = 0; i < n; i++) {
            cc_mem[dst + i] = src[i];
            if ((unsigned char)src[i] == (unsigned char)c) return num_ptr(dst + i + 1);
        }
        return num_int(0);
    }
    if (strcmp(name, "memset_explicit") == 0) {
        int dst = (int)args[0].d, c = num_to_int(args[1]) & 0xff, n = num_to_int(args[2]);
        int i;
        if (dst && n > 0) for (i = 0; i < n; i++) cc_mem[dst + i] = (char)c;
        return args[0];
    }
    if (strcmp(name, "aligned_alloc") == 0) {
        int sz = nargs > 1 ? (int)num_to_int(args[1]) : 0;
        int a = heap_alloc(sz > 0 ? sz : 1);
        return a ? num_ptr(a) : num_int(0);
    }
    if (strcmp(name, "free_sized") == 0 || strcmp(name, "free_aligned_sized") == 0) {
        if (nargs > 0 && args[0].kind == NUM_PTR && (int)args[0].d != 0) heap_free((int)args[0].d);
        return num_int(0);
    }
    if (strcmp(name, "memalignment") == 0) {
        int a = nargs > 0 ? (int)args[0].d : 0;
        if (a == 0) return num_int(0);
        if ((a & 15) == 0) return num_int(16);
        if ((a & 7) == 0) return num_int(8);
        if ((a & 3) == 0) return num_int(4);
        if ((a & 1) == 0) return num_int(2);
        return num_int(1);
    }
    if (strcmp(name, "memchr") == 0) {
        const char *s = cc_cstr(args[0]);
        int c = num_to_int(args[1]) & 0xff;
        int n = num_to_int(args[2]);
        int i;
        for (i = 0; i < n; i++) {
            if ((unsigned char)s[i] == (unsigned char)c) return cc_ptr_into(args[0], i);
        }
        return num_int(0);
    }
    if (strcmp(name, "strerror") == 0) {
        const char *msg = "error";
        int e = nargs > 0 ? num_to_int(args[0]) : 0;
        int n, h;
        if (e == 0) msg = "Success";
        else if (e == 2) msg = "No such file or directory";
        else if (e == 12) msg = "Not enough memory";
        else if (e == 22) msg = "Invalid argument";
        n = (int)strlen(msg) + 1;
        h = heap_alloc(n);
        if (h) memcpy(cc_mem + h, msg, (size_t)n);
        return h ? num_ptr(h) : num_int(0);
    }
    if (strcmp(name, "atol") == 0 || strcmp(name, "atoll") == 0) {
        int64_t v = 0;
        cc_parse_int_str(cc_cstr(args[0]), 10, &v, 0, 0);
        if (strcmp(name, "atol") == 0) return num_int((int32_t)v);
        return num_ll(v);
    }
    if (strcmp(name, "strtol") == 0 || strcmp(name, "strtoul") == 0 ||
        strcmp(name, "strtoll") == 0 || strcmp(name, "strtoull") == 0) {
        int base = nargs > 2 ? num_to_int(args[2]) : 10;
        int64_t v = 0;
        int eo = 0, neg = 0;
        Num src = args[0];
        if (src.kind == NUM_STR) src = cc_ptr_into(src, 0);
        cc_parse_int_str(cc_cstr(src), base, &v, &eo, &neg);
        if (nargs > 1 && args[1].kind == NUM_PTR && (int)args[1].d != 0) {
            int32_t endp = (int)src.d + eo;
            memcpy(cc_mem + (int)args[1].d, &endp, 4);
        }
        if (strcmp(name, "strtoul") == 0) {
            if (v < 0) v = 0;
            if (v > 4294967295LL) v = 4294967295LL;
            return num_uint((uint32_t)v);
        }
        if (strcmp(name, "strtoull") == 0) return num_ull((uint64_t)v);
        if (strcmp(name, "strtol") == 0) {
            if (v > 2147483647LL) v = 2147483647LL;
            if (v < -2147483647LL - 1LL) v = -2147483647LL - 1LL;
            return num_int((int32_t)v);
        }
        return num_ll(v);
    }
    if (strcmp(name, "strtod") == 0 || strcmp(name, "strtof") == 0 ||
        strcmp(name, "strtold") == 0) {
        int eo = 0;
        Num src = args[0];
        double v;
        if (src.kind == NUM_STR) src = cc_ptr_into(src, 0);
        v = cc_parse_double_str(cc_cstr(src), &eo);
        if (nargs > 1 && args[1].kind == NUM_PTR && (int)args[1].d != 0) {
            int32_t endp = (int)src.d + eo;
            memcpy(cc_mem + (int)args[1].d, &endp, 4);
        }
        return num_dbl(v);
    }
    if (strcmp(name, "labs") == 0 || strcmp(name, "llabs") == 0) {
        int64_t v = (name[0] == 'l') ? num_to_ll(args[0]) : num_to_int(args[0]);
        if (v < 0) v = -v;
        return (name[0] == 'l') ? num_ll(v) : num_int((int)v);
    }
    if (strcmp(name, "div") == 0 || strcmp(name, "ldiv") == 0 ||
        strcmp(name, "lldiv") == 0) {
        int64_t a = (name[0] == 'l') ? num_to_ll(args[0]) : num_to_int(args[0]);
        int64_t b = (name[0] == 'l') ? num_to_ll(args[1]) : num_to_int(args[1]);
        int64_t qq;
        if (b == 0) { cc_fail("division by zero"); return num_int(0); }
        qq = cc_sdiv64(a, b);
        if (strcmp(name, "lldiv") == 0) {
            int64_t rr = a - qq * b;
            int hp = heap_alloc(16);
            if (hp == 0) return num_int(0);
            memcpy(cc_mem + hp, &qq, 8);
            memcpy(cc_mem + hp + 8, &rr, 8);
            return num_struct(hp);
        }
        return cc_make_div_result((int32_t)qq, (int32_t)(a - qq * b), 0);
    }
    if (strcmp(name, "qsort") == 0) {
        int base = (int)args[0].d, n = num_to_int(args[1]), sz = num_to_int(args[2]);
        int fi = cc_fn_index(args[3]);
        int tmp = heap_alloc(sz > 0 ? sz : 1);
        int i, j;
        if (tmp == 0 || fi < 0) return num_int(0);
        for (i = 0; i < n; i++) {
            for (j = 0; j + 1 < n - i; j++) {
                Num ca[2];
                Num r;
                int a1 = base + j * sz, a2 = a1 + sz;
                ca[0] = num_ptr(a1); ca[1] = num_ptr(a2);
                r = call_index(fi, 2, ca);
                if (cc_err) return num_int(0);
                if (num_to_int(r) > 0) {
                    memcpy(cc_mem + tmp, cc_mem + a1, (size_t)sz);
                    memcpy(cc_mem + a1, cc_mem + a2, (size_t)sz);
                    memcpy(cc_mem + a2, cc_mem + tmp, (size_t)sz);
                }
            }
        }
        return num_int(0);
    }
    if (strcmp(name, "bsearch") == 0) {
        int key = (int)args[0].d, base = (int)args[1].d;
        int n = num_to_int(args[2]), sz = num_to_int(args[3]);
        int fi = cc_fn_index(args[4]);
        int lo = 0, hi = n - 1;
        while (lo <= hi && fi >= 0) {
            int mid = (lo + hi) / 2;
            Num ca[2];
            Num r;
            int mv = base + mid * sz;
            ca[0] = num_ptr(key); ca[1] = num_ptr(mv);
            r = call_index(fi, 2, ca);
            if (cc_err) return num_int(0);
            if (num_to_int(r) == 0) return num_ptr(mv);
            if (num_to_int(r) < 0) hi = mid - 1;
            else lo = mid + 1;
        }
        return num_int(0);
    }
    if (strcmp(name, "getenv") == 0) return num_int(0);
    if (strcmp(name, "system") == 0) return num_int(0);
    if (strcmp(name, "fgetc") == 0 || strcmp(name, "getc") == 0) {
        CcFile *f = cc_file_get(num_to_int(args[0]));
        char ch;
        int rc;
        if (!f || f->writing) return num_int(-1);
        if (f->pos >= f->size) { f->eof = 1; return num_int(-1); }
        rc = fat_read_file_at(f->dir, f->name, f->pos, (uint8_t *)&ch, 1);
        if (rc != 0) return num_int(-1);
        f->pos++;
        return num_int((unsigned char)ch);
    }
    if (strcmp(name, "getchar") == 0) return num_int(-1);
    if (strcmp(name, "ungetc") == 0) {
        CcFile *f = cc_file_get(num_to_int(args[1]));
        if (f && f->pos > 0) f->pos--;
        return nargs > 0 ? num_int(num_to_int(args[0])) : num_int(-1);
    }
    if (strcmp(name, "putc") == 0) {
        Num a2[2];
        a2[0] = args[0]; a2[1] = args[1];
        return b_fputc(2, a2);
    }
    if (strcmp(name, "fflush") == 0 || strcmp(name, "ferror") == 0 ||
        strcmp(name, "clearerr") == 0) {
        return num_int(0);
    }
    if (strcmp(name, "perror") == 0) {
        const char *s = nargs > 0 ? cc_cstr(args[0]) : "";
        if (s && s[0]) { cc_text(s); cc_text(": "); }
        cc_text("error\n");
        return num_int(0);
    }
    if (strcmp(name, "isblank") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(c == ' ' || c == '\t');
    }
    if (strcmp(name, "isascii") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(c >= 0 && c <= 127);
    }
    if (strcmp(name, "toascii") == 0) return num_int(num_to_int(args[0]) & 0x7f);
    if (strcmp(name, "isxdigit") == 0) {
        int c = nargs > 0 ? num_to_int(args[0]) : 0;
        return num_int(cc_digit_val(c) < 16);
    }
    if (strcmp(name, "tan") == 0) return num_dbl(m_tan(args[0].d));
    if (strcmp(name, "asin") == 0) return num_dbl(m_asin(args[0].d));
    if (strcmp(name, "acos") == 0) return num_dbl(m_acos(args[0].d));
    if (strcmp(name, "atan") == 0) return num_dbl(m_atan(args[0].d));
    if (strcmp(name, "atan2") == 0) return num_dbl(m_atan2(args[0].d, args[1].d));
    if (strcmp(name, "sinh") == 0) return num_dbl(m_sinh(args[0].d));
    if (strcmp(name, "cosh") == 0) return num_dbl(m_cosh(args[0].d));
    if (strcmp(name, "tanh") == 0) return num_dbl(m_tanh(args[0].d));
    if (strcmp(name, "log10") == 0) return num_dbl(m_log10(args[0].d));
    if (strcmp(name, "log2") == 0) return num_dbl(m_log2(args[0].d));
    if (strcmp(name, "exp2") == 0) return num_dbl(m_exp2(args[0].d));
    if (strcmp(name, "trunc") == 0) return num_dbl(m_trunc(args[0].d));
    if (strcmp(name, "round") == 0) return num_dbl(m_round(args[0].d));
    if (strcmp(name, "fmod") == 0) return num_dbl(m_fmod(args[0].d, args[1].d));
    if (strcmp(name, "cbrt") == 0) return num_dbl(m_cbrt(args[0].d));
    if (strcmp(name, "hypot") == 0) return num_dbl(m_hypot(args[0].d, args[1].d));
    if (strcmp(name, "fmin") == 0) return num_dbl(args[0].d < args[1].d ? args[0].d : args[1].d);
    if (strcmp(name, "fmax") == 0) return num_dbl(args[0].d > args[1].d ? args[0].d : args[1].d);
    if (strcmp(name, "fdim") == 0) return num_dbl(args[0].d > args[1].d ? args[0].d - args[1].d : 0.0);
    if (strcmp(name, "ldexp") == 0 || strcmp(name, "scalbn") == 0) {
        return num_dbl(args[0].d * m_pow(2.0, args[1].d));
    }
    if (strcmp(name, "frexp") == 0) {
        double x = args[0].d;
        int e = 0;
        if (x != 0.0) {
            while (m_fabs(x) >= 1.0) { x /= 2.0; e++; }
            while (m_fabs(x) < 0.5) { x *= 2.0; e--; }
        }
        if (nargs > 1 && args[1].kind == NUM_PTR) cc_store_i32((int)args[1].d, e);
        return num_dbl(x);
    }
    if (strcmp(name, "modf") == 0) {
        double ip = m_trunc(args[0].d);
        if (nargs > 1 && args[1].kind == NUM_PTR) {
            memcpy(cc_mem + (int)args[1].d, &ip, 8);
        }
        return num_dbl(args[0].d - ip);
    }
    if (strcmp(name, "isnan") == 0 || strcmp(name, "__builtin_isnan") == 0) return num_int(args[0].d != args[0].d);
    if (strcmp(name, "isinf") == 0) {
        double x = args[0].d;
        return num_int(x == 1.0/0.0 || x == -1.0/0.0);
    }
    if (strcmp(name, "isinf") == 0 || strcmp(name, "__builtin_isinf") == 0) return num_int(args[0].d == 1.0/0.0 || args[0].d == -1.0/0.0);
    if (strcmp(name, "isnormal") == 0 || strcmp(name, "__builtin_isnormal") == 0) return num_int(args[0].d == args[0].d && args[0].d != 0.0 && (args[0].d == 1.0/0.0 || args[0].d == -1.0/0.0) == 0);
    if (strcmp(name, "isfinite") == 0 || strcmp(name, "__builtin_isfinite") == 0) {
        double x = args[0].d;
        return num_int(x == x && x != 1.0/0.0 && x != -1.0/0.0);
    }
    if (strcmp(name, "signbit") == 0) {
        double x = args[0].d;
        return num_int(x != 0.0 && (x < 0.0));
    }
    if (strcmp(name, "nan") == 0) return num_dbl(0.0 / 0.0);
    if (strcmp(name, "sqrtf") == 0) return num_dbl(m_sqrt(args[0].d));
    if (strcmp(name, "fabsf") == 0) return num_dbl(m_fabs(args[0].d));
    if (strcmp(name, "floorf") == 0) return num_dbl(m_floor(args[0].d));
    if (strcmp(name, "ceilf") == 0) return num_dbl(m_ceil(args[0].d));
    if (strcmp(name, "powf") == 0) return num_dbl(m_pow(args[0].d, args[1].d));
    if (strcmp(name, "expf") == 0) return num_dbl(m_exp(args[0].d));
    if (strcmp(name, "logf") == 0) return num_dbl(m_log(args[0].d));
    if (strcmp(name, "sinf") == 0) return num_dbl(m_sin(args[0].d));
    if (strcmp(name, "cosf") == 0) return num_dbl(m_cos(args[0].d));
    if (strcmp(name, "__builtin_unreachable") == 0) return num_int(0);
    if (strcmp(name, "__builtin_clz_w") == 0 || strcmp(name, "__builtin_ctz_w") == 0 ||
        strcmp(name, "__builtin_popcount_w") == 0 || strcmp(name, "__builtin_leading_ones_w") == 0 ||
        strcmp(name, "__builtin_trailing_ones_w") == 0) {
        uint64_t x = num_to_ull(args[0]);
        int bits = nargs > 1 ? num_to_int(args[1]) : 64;
        uint64_t mask;
        int i, c = 0;
        if (bits < 1) bits = 1;
        if (bits > 64) bits = 64;
        mask = (bits == 64) ? ~0ULL : (((uint64_t)1 << bits) - 1ULL);
        x &= mask;
        if (strcmp(name, "__builtin_clz_w") == 0 || strcmp(name, "__builtin_leading_ones_w") == 0) {
            if (strcmp(name, "__builtin_leading_ones_w") == 0) x = (~x) & mask;
            if (x == 0) return num_int(bits);
            c = 0;
            for (i = bits - 1; i >= 0; i--) { if ((x >> i) & 1ULL) break; c++; }
            return num_int(c);
        }
        if (strcmp(name, "__builtin_ctz_w") == 0 || strcmp(name, "__builtin_trailing_ones_w") == 0) {
            if (strcmp(name, "__builtin_trailing_ones_w") == 0) x = (~x) & mask;
            if (x == 0) return num_int(bits);
            c = 0;
            while (((x >> c) & 1ULL) == 0) c++;
            return num_int(c);
        }
        for (i = 0; i < bits; i++) c += (int)((x >> i) & 1ULL);
        return num_int(c);
    }
    if (strcmp(name, "__builtin_popcount") == 0 ||
        strcmp(name, "__builtin_count_ones") == 0) {
        uint32_t v = (uint32_t)num_to_int(args[0]);
        int c = 0;
        while (v) { c += (int)(v & 1u); v >>= 1; }
        return num_int(c);
    }
    if (strcmp(name, "__builtin_clz") == 0) {
        uint32_t v = (uint32_t)num_to_int(args[0]);
        int c = 0;
        if (v == 0) return num_int(32);
        while ((v & 0x80000000u) == 0) { c++; v <<= 1; }
        return num_int(c);
    }
    if (strcmp(name, "__builtin_ctz") == 0) {
        uint32_t v = (uint32_t)num_to_int(args[0]);
        int c = 0;
        if (v == 0) return num_int(32);
        while ((v & 1u) == 0) { c++; v >>= 1; }
        return num_int(c);
    }
    if (strcmp(name, "__builtin_bit_width") == 0) {
        uint32_t v = (uint32_t)num_to_int(args[0]);
        int c = 0;
        while (v) { c++; v >>= 1; }
        return num_int(c);
    }
    if (strcmp(name, "__builtin_bit_floor") == 0) {
        uint32_t v = (uint32_t)num_to_int(args[0]), r = 1;
        if (v == 0) return num_uint(0);
        while (v > 1) { v >>= 1; r <<= 1; }
        return num_uint(r);
    }
    if (strcmp(name, "__builtin_bit_ceil") == 0) {
        uint32_t v = (uint32_t)num_to_int(args[0]);
        uint32_t r = 1;
        if (v == 0) return num_uint(0);
        while (r < v) r <<= 1;
        return num_uint(r);
    }
    if (strcmp(name, "__builtin_ckd_add") == 0 ||
        strcmp(name, "__builtin_ckd_sub") == 0 ||
        strcmp(name, "__builtin_ckd_mul") == 0) {
        int64_t a = num_to_ll(args[1]), b = num_to_ll(args[2]);
        int64_t r = 0;
        int ov = 0;
        int sz = nargs > 3 ? num_to_int(args[3]) : 4;
        int uns = nargs > 4 ? (int)num_to_int(args[4]) : (int)(args[1].uns || args[2].uns);
        int is_add = (strcmp(name, "__builtin_ckd_add") == 0);
        int is_sub = (strcmp(name, "__builtin_ckd_sub") == 0);
        if (sz == 1) {
            if (uns) { unsigned char z; ov = is_add ? __builtin_add_overflow((unsigned char)a, (unsigned char)b, &z) : is_sub ? __builtin_sub_overflow((unsigned char)a, (unsigned char)b, &z) : __builtin_mul_overflow((unsigned char)a, (unsigned char)b, &z); r = z; }
            else { signed char z; ov = is_add ? __builtin_add_overflow((signed char)a, (signed char)b, &z) : is_sub ? __builtin_sub_overflow((signed char)a, (signed char)b, &z) : __builtin_mul_overflow((signed char)a, (signed char)b, &z); r = z; }
        } else if (sz == 2) {
            if (uns) { unsigned short z; ov = is_add ? __builtin_add_overflow((unsigned short)a, (unsigned short)b, &z) : is_sub ? __builtin_sub_overflow((unsigned short)a, (unsigned short)b, &z) : __builtin_mul_overflow((unsigned short)a, (unsigned short)b, &z); r = z; }
            else { short z; ov = is_add ? __builtin_add_overflow((short)a, (short)b, &z) : is_sub ? __builtin_sub_overflow((short)a, (short)b, &z) : __builtin_mul_overflow((short)a, (short)b, &z); r = z; }
        } else if (sz == 8) {
            if (uns) { unsigned long long z; ov = is_add ? __builtin_add_overflow((unsigned long long)a, (unsigned long long)b, &z) : is_sub ? __builtin_sub_overflow((unsigned long long)a, (unsigned long long)b, &z) : __builtin_mul_overflow((unsigned long long)a, (unsigned long long)b, &z); r = (int64_t)z; }
            else { long long z; ov = is_add ? __builtin_add_overflow((long long)a, (long long)b, &z) : is_sub ? __builtin_sub_overflow((long long)a, (long long)b, &z) : __builtin_mul_overflow((long long)a, (long long)b, &z); r = z; }
        } else {
            if (uns) { unsigned int z; ov = is_add ? __builtin_add_overflow((unsigned int)a, (unsigned int)b, &z) : is_sub ? __builtin_sub_overflow((unsigned int)a, (unsigned int)b, &z) : __builtin_mul_overflow((unsigned int)a, (unsigned int)b, &z); r = z; }
            else { int z; ov = is_add ? __builtin_add_overflow((int)a, (int)b, &z) : is_sub ? __builtin_sub_overflow((int)a, (int)b, &z) : __builtin_mul_overflow((int)a, (int)b, &z); r = z; }
        }
        if (args[0].kind == NUM_PTR && (int)args[0].d != 0) {
            if (sz == 1) cc_mem[(int)args[0].d] = (unsigned char)r;
            else if (sz == 2) { short sv = (short)r; memcpy(cc_mem + (int)args[0].d, &sv, 2); }
            else if (sz == 8) { memcpy(cc_mem + (int)args[0].d, &r, 8); }
            else { int32_t out = (int32_t)r; memcpy(cc_mem + (int)args[0].d, &out, 4); }
        }
        return num_int(ov);
    }
    if (strcmp(name, "__builtin_atomic_load") == 0 ||
        strcmp(name, "__builtin_atomic_store") == 0 ||
        strcmp(name, "__builtin_atomic_fetch_add") == 0 ||
        strcmp(name, "__builtin_atomic_fetch_sub") == 0 ||
        strcmp(name, "__builtin_atomic_exchange") == 0) {
        int addr = (int)args[0].d;
        int64_t old = 0;
        int sz = (int)args[nargs - 1].d;
        if (sz != 1 && sz != 2 && sz != 4 && sz != 8) sz = 4;
        memcpy(&old, cc_mem + addr, (size_t)sz);
        if (strcmp(name, "__builtin_atomic_load") == 0) return num_ll(old);
        if (strcmp(name, "__builtin_atomic_store") == 0) {
            int64_t nv = num_to_ll(args[1]);
            memcpy(cc_mem + addr, &nv, (size_t)sz);
            return num_int(0);
        }
        if (strcmp(name, "__builtin_atomic_exchange") == 0) {
            int64_t nv = num_to_ll(args[1]);
            memcpy(cc_mem + addr, &nv, (size_t)sz);
            return num_ll(old);
        }
        {
            int64_t delta = num_to_ll(args[1]);
            int64_t nv = (name[23] == 's') ? old - delta : old + delta;
            memcpy(cc_mem + addr, &nv, (size_t)sz);
            return num_ll(old);
        }
    }
    if (strcmp(name, "time") == 0) {
        int32_t t = 0;
        if (nargs > 0 && args[0].kind == NUM_PTR && (int)args[0].d) {
            memcpy(cc_mem + (int)args[0].d, &t, 4);
        }
        return num_ll(0);
    }
    if (strcmp(name, "clock") == 0) return num_ll(0);
    if (strcmp(name, "difftime") == 0) return num_dbl(num_to_double(args[0]) - num_to_double(args[1]));
    if (strcmp(name, "localtime") == 0 || strcmp(name, "gmtime") == 0) {
        int h = heap_alloc(36);
        if (h) {
            memset(cc_mem + h, 0, 36);
            cc_store_i32(h + 20, 126); /* 2026 */
        }
        return h ? num_ptr(h) : num_int(0);
    }
    if (strcmp(name, "mktime") == 0) return num_ll(0);
    if (strcmp(name, "asctime") == 0 || strcmp(name, "ctime") == 0) {
        const char *s = "Thu Jan  1 00:00:00 2026\n";
        int n = (int)strlen(s) + 1, h = heap_alloc(n);
        if (h) memcpy(cc_mem + h, s, (size_t)n);
        return h ? num_ptr(h) : num_int(0);
    }
    if (strcmp(name, "wcslen") == 0) {
        int base = (int)args[0].d, n = 0;
        while (base + n * 4 < CC_MEM_SIZE) {
            int32_t c = 0;
            memcpy(&c, cc_mem + base + n * 4, 4);
            if (c == 0) break;
            n++;
        }
        return num_int(n);
    }
    if (strcmp(name, "wcscmp") == 0) {
        int a1 = (int)args[0].d, a2 = (int)args[1].d, i = 0;
        while (1) {
            int32_t c1 = 0, c2 = 0;
            memcpy(&c1, cc_mem + a1 + i * 4, 4);
            memcpy(&c2, cc_mem + a2 + i * 4, 4);
            if (c1 != c2 || c1 == 0) return num_int(c1 - c2);
            i++;
        }
    }
    if (strcmp(name, "wcscpy") == 0 || strcmp(name, "wcsncpy") == 0) {
        int dst = (int)args[0].d, src = (int)args[1].d, i = 0;
        int lim = nargs > 2 ? num_to_int(args[2]) : 100000;
        while (i < lim) {
            int32_t c = 0;
            memcpy(&c, cc_mem + src + i * 4, 4);
            memcpy(cc_mem + dst + i * 4, &c, 4);
            if (c == 0) break;
            i++;
        }
        if (strcmp(name, "wcsncpy") == 0) {
            while (i < lim) { int32_t z = 0; memcpy(cc_mem + dst + i * 4, &z, 4); i++; }
        }
        return args[0];
    }
    if (strcmp(name, "wcschr") == 0) {
        int base = (int)args[0].d, i = 0, want = num_to_int(args[1]);
        while (1) {
            int32_t c = 0;
            memcpy(&c, cc_mem + base + i * 4, 4);
            if (c == want) return num_ptr(base + i * 4);
            if (c == 0) return num_int(0);
            i++;
        }
    }
    if (strcmp(name, "wcscat") == 0 || strcmp(name, "wcsncat") == 0) {
        int dst = (int)args[0].d, src = (int)args[1].d, i = 0, j = 0;
        int lim = (strcmp(name, "wcsncat") == 0 && nargs > 2) ? num_to_int(args[2]) : 100000;
        while (1) { int32_t c = 0; memcpy(&c, cc_mem + dst + i * 4, 4); if (c == 0) break; i++; }
        while (j < lim) {
            int32_t c = 0; memcpy(&c, cc_mem + src + j * 4, 4);
            memcpy(cc_mem + dst + (i + j) * 4, &c, 4);
            if (c == 0) break;
            j++;
        }
        if (j >= lim) { int32_t z = 0; memcpy(cc_mem + dst + (i + j) * 4, &z, 4); }
        return args[0];
    }
    if (strcmp(name, "wcsncmp") == 0) {
        int a1 = (int)args[0].d, a2 = (int)args[1].d, i = 0;
        int lim = num_to_int(args[2]);
        while (i < lim) {
            int32_t c1 = 0, c2 = 0;
            memcpy(&c1, cc_mem + a1 + i * 4, 4);
            memcpy(&c2, cc_mem + a2 + i * 4, 4);
            if (c1 != c2 || c1 == 0) return num_int(c1 - c2);
            i++;
        }
        return num_int(0);
    }
    if (strcmp(name, "wcsrchr") == 0) {
        int base = (int)args[0].d, i = 0, want = num_to_int(args[1]);
        int found = 0;
        while (1) {
            int32_t c = 0;
            memcpy(&c, cc_mem + base + i * 4, 4);
            if (c == want) found = base + i * 4;
            if (c == 0) break;
            i++;
        }
        return found ? num_ptr(found) : num_int(0);
    }
    if (strcmp(name, "wcsstr") == 0) {
        int a1 = (int)args[0].d, a2 = (int)args[1].d;
        int i, j;
        for (i = 0; ; i++) {
            int32_t c1 = 0;
            memcpy(&c1, cc_mem + a1 + i * 4, 4);
            for (j = 0; ; j++) {
                int32_t c2 = 0, cc = 0;
                memcpy(&c2, cc_mem + a2 + j * 4, 4);
                if (c2 == 0) return num_ptr(a1 + i * 4);
                memcpy(&cc, cc_mem + a1 + (i + j) * 4, 4);
                if (cc != c2) break;
            }
            if (c1 == 0) break;
        }
        return num_int(0);
    }
    if (strcmp(name, "wcsspn") == 0 || strcmp(name, "wcscspn") == 0) {
        int a1 = (int)args[0].d, a2 = (int)args[1].d, i = 0;
        int want = (strcmp(name, "wcsspn") == 0);
        for (;;) {
            int32_t c = 0; int j = 0, found = 0;
            memcpy(&c, cc_mem + a1 + i * 4, 4);
            if (c == 0) break;
            for (;;) {
                int32_t d = 0;
                memcpy(&d, cc_mem + a2 + j * 4, 4);
                if (d == 0) break;
                if (d == c) { found = 1; break; }
                j++;
            }
            if (found != want) break;
            i++;
        }
        return num_int(i);
    }
    if (strcmp(name, "mbstowcs") == 0) {
        int dst = (int)args[0].d, n = num_to_int(args[2]), i;
        const char *s = cc_cstr(args[1]);
        if (dst == 0) return num_int((int)strlen(s));
        for (i = 0; i < n && s[i]; i++) {
            int32_t c = (unsigned char)s[i];
            memcpy(cc_mem + dst + i * 4, &c, 4);
        }
        if (i < n) { int32_t z = 0; memcpy(cc_mem + dst + i * 4, &z, 4); }
        return num_int(i);
    }
    if (strcmp(name, "wcstombs") == 0) {
        int n = num_to_int(args[2]), i = 0;
        char *dst = args[0].kind == NUM_PTR ? (char *)(cc_mem + (int)args[0].d) : 0;
        int src = (int)args[1].d;
        if (dst == 0) {
            while (1) { int32_t c = 0; memcpy(&c, cc_mem + src + i * 4, 4); if (!c) break; i++; }
            return num_int(i);
        }
        while (i < n) {
            int32_t c = 0;
            memcpy(&c, cc_mem + src + i * 4, 4);
            if (c == 0) { dst[i] = 0; return num_int(i); }
            dst[i] = (char)c;
            i++;
        }
        return num_int(i);
    }
    if (strcmp(name, "setlocale") == 0) {
        const char *s = "C";
        int h = heap_alloc(2);
        if (h) { cc_mem[h] = 'C'; cc_mem[h + 1] = 0; }
        return h ? num_ptr(h) : num_int(0);
    }
    if (strcmp(name, "localeconv") == 0) {
        int h = heap_alloc(64);
        if (h) {
            int z = heap_alloc(2);
            memset(cc_mem + h, 0, 64);
            if (z) { cc_mem[z] = '.'; cc_mem[z + 1] = 0; }
            cc_store_i32(h, z);
        }
        return h ? num_ptr(h) : num_int(0);
    }
    if (strcmp(name, "signal") == 0) return num_ptr(0);
    if (strcmp(name, "raise") == 0) return num_int(0);
    if (strcmp(name, "feclearexcept") == 0 || strcmp(name, "feraiseexcept") == 0 ||
        strcmp(name, "fetestexcept") == 0 || strcmp(name, "fegetround") == 0 ||
        strcmp(name, "fesetround") == 0 || strcmp(name, "feholdexcept") == 0 ||
        strcmp(name, "feupdateenv") == 0 || strcmp(name, "fesetenv") == 0) {
        return num_int(0);
    }
    if (strcmp(name, "thrd_create") == 0) return num_int(2);
    if (strcmp(name, "thrd_join") == 0) return num_int(2);
    if (strcmp(name, "thrd_exit") == 0) return num_int(0);
    if (strcmp(name, "thrd_current") == 0) return num_uint(1);
    if (strcmp(name, "thrd_equal") == 0) return num_int(1);
    if (strcmp(name, "mtx_init") == 0) return num_int(0);
    if (strcmp(name, "mtx_lock") == 0 || strcmp(name, "mtx_unlock") == 0 ||
        strcmp(name, "mtx_destroy") == 0) return num_int(0);
    if (strcmp(name, "call_once") == 0) return num_int(0);
    if (strcmp(name, "towupper") == 0) {
        int c = num_to_int(args[0]); if (c >= 'a' && c <= 'z') c -= 32; return num_int(c);
    }
    if (strcmp(name, "towlower") == 0) {
        int c = num_to_int(args[0]); if (c >= 'A' && c <= 'Z') c += 32; return num_int(c);
    }
    if (strcmp(name, "iswdigit") == 0) return num_int(cc_isdigit_char(num_to_int(args[0])));
    if (strcmp(name, "iswalpha") == 0) return num_int(cc_isalpha_char(num_to_int(args[0])));
    if (strcmp(name, "iswspace") == 0) return num_int(cc_isspace_char(num_to_int(args[0])));

    index = resolve_function(name);
    if (index < 0) {
        cc_fail("call to undefined function");
        return num_int(0);
    }
    return call_index(index, nargs, args);
}

static Num call_index(int index, int nargs, const Num *args)
{
    if (depth >= CC_MAX_DEPTH) {
        cc_fail("recursion too deep");
        return num_int(0);
    }
    {
        Function *f = &funcs[index];
        Frame *frame = &frames[depth];
        int i;
        int saved_stack = stack_used;

        for (i = 0; i < CC_MAX_VARS; i++) {
            frame->types[i].kind = TK_INT;
            frame->types[i].dims = 0;
            frame->addr[i] = 0;
        }
        frame->stack_base = stack_used;
        frame->nvars = f->nvars;
        frame_func[depth] = index;
        va_frame_base[depth] = 0;
        va_frame_count[depth] = 0;
        if (f->is_variadic && nargs > f->nparams) {
            int extra = nargs - f->nparams;
            int vb = heap_alloc(extra * 8);
            int j;
            if (vb == 0) {
                cc_fail("out of memory for variable arguments");
                return num_int(0);
            }
            memset(cc_mem + vb, 0, extra * 8);
            for (j = 0; j < extra; j++) {
                Num av = args[f->nparams + j];
                int dst = vb + j * 8;
                if (av.kind == NUM_DBL) {
                    double dv = av.d;
                    memcpy(cc_mem + dst, &dv, 8);
                } else if (av.kind == NUM_STRUCT) {
                    cc_fail("passing struct through ... is not supported");
                    return num_int(0);
                } else {
                    int64_t iv = av.i;
                    memcpy(cc_mem + dst, &iv, 8);
                }
            }
            va_frame_base[depth] = vb;
            va_frame_count[depth] = extra;
        }

        /* parameters occupy the first slots, in declaration order */
        for (i = 0; i < f->nparams && i < nargs; i++) {
            int slot = -1;
            int j;

            for (j = 0; j < f->nvars; j++) {
                if (strcmp(var_names[index][j], param_names[index][i]) == 0) {
                    slot = j;
                    break;
                }
            }
            if (slot >= 0 && var_type[index][slot].dims == 0) {
                Type pt = var_type[index][slot];
                int a;

                frame->types[slot] = pt;
                a = stack_used;
                stack_used += type_size(&pt);
                frame->addr[slot] = a;
                mem_store(a, &pt, args[i]);
            }
        }

        depth++;
        flow = 0;
        goto_pending = 0;
        goto_target = 0;
        return_value = num_int(0);
        exec(f->body);
        if (goto_pending && !cc_err) {
            cc_fail("undefined label");
            goto_pending = 0;
        }
        depth--;
        {
            Type rt = f->ret_type;

            if (rt.kind == TK_STRUCT && rt.dims == 0 && rt.sid >= 0 &&
                rt.sid < nstructs && return_value.kind == NUM_STRUCT) {
                int sz = structs[rt.sid].size;
                int src = (int)return_value.d;

                if (sz > 0 && sz <= CC_RET_SLOT && src > 0) {
                    int dst = CC_STATIC_END - CC_RET_SLOTS * CC_RET_SLOT +
                              ret_slot * CC_RET_SLOT;

                    memcpy(cc_mem + dst, cc_mem + src, sz);
                    ret_slot = (ret_slot + 1) % CC_RET_SLOTS;
                    return_value = num_struct(dst);
                }
            }
        }
        stack_used = saved_stack;
        {
            Num result = return_value;

            flow = 0;
            return_value = num_int(0);
            return result;
        }
    }
}

static Num call_node(int node)
{
    Num args[CC_MAX_PARAMS];
    int nargs = 0;
    int arg = nodes[node].b;
    const char *name = call_name_table[nodes[node].a];

    while (arg != 0 && nargs < CC_MAX_PARAMS) {
        args[nargs++] = eval(nodes[arg].a);
        arg = nodes[arg].b;
    }
    return call_function(name, nargs, args);
}

static Num eval_binary(int node)
{
    char op = (char)nodes[node].a;
    Num left;

    if (op == ',') {
        eval(nodes[node].b);
        if (cc_err) {
            return num_int(0);
        }
        return eval(nodes[node].c);
    }
    if (op == 'A' || op == 'O') {
        left = eval(nodes[node].b);
        if (op == 'A' && !num_truth(left)) {
            return num_int(0);
        }
        if (op == 'O' && num_truth(left)) {
            return num_int(1);
        }
        return num_int(num_truth(eval(nodes[node].c)) ? 1 : 0);
    }

    left = eval(nodes[node].b);
    {
        Num right = eval(nodes[node].c);

        if (cc_err) {
            return num_int(0);
        }
        if (left.kind == NUM_PTR || right.kind == NUM_PTR) {
            int step = ptr_step(&node_type[node]);

            if (step <= 0) {
                step = 1;
            }
            if (op == '+' && left.kind == NUM_PTR) {
                return num_ptr((int32_t)num_to_ll(left) +
                               (int32_t)num_to_ll(right) * step);
            }
            if (op == '+' && right.kind == NUM_PTR) {
                return num_ptr((int32_t)num_to_ll(right) +
                               (int32_t)num_to_ll(left) * step);
            }
            if (op == '-' && left.kind == NUM_PTR && right.kind != NUM_PTR) {
                return num_ptr((int32_t)num_to_ll(left) -
                               (int32_t)num_to_ll(right) * step);
            }
            if (op == '-' && left.kind == NUM_PTR && right.kind == NUM_PTR) {
                return num_int(((int32_t)num_to_ll(left) -
                                (int32_t)num_to_ll(right)) / step);
            }
            switch (op) {
            case 0x61:
                return num_int(num_to_ull(left) < num_to_ull(right));
            case 0x62:
                return num_int(num_to_ull(left) <= num_to_ull(right));
            case 0x63:
                return num_int(num_to_ull(left) > num_to_ull(right));
            case 0x64:
                return num_int(num_to_ull(left) >= num_to_ull(right));
            case 0x65:
                return num_int(num_to_ull(left) == num_to_ull(right));
            case 0x66:
                return num_int(num_to_ull(left) != num_to_ull(right));
            default:
                cc_fail("pointer used with an arithmetic operator");
                return num_int(0);
            }
        }
        if (op >= 0x61 && op <= 0x66) {
            int dbl = (left.kind == NUM_DBL || right.kind == NUM_DBL);
            int isll = (left.kind == NUM_INT && left.ll) ||
                       (right.kind == NUM_INT && right.ll);
            int cmp = 0;

            if (dbl) {
                double a = num_to_double(left);
                double b = num_to_double(right);
                switch (op) {
                case 0x61: cmp = a < b; break;
                case 0x62: cmp = a <= b; break;
                case 0x63: cmp = a > b; break;
                case 0x64: cmp = a >= b; break;
                case 0x65: cmp = a == b; break;
                case 0x66: cmp = a != b; break;
                }
            } else if (isll) {
                int uns = (left.kind == NUM_INT && left.ll && left.uns) ||
                          (right.kind == NUM_INT && right.ll && right.uns);
                if (uns) {
                    uint64_t a = num_to_ull(left);
                    uint64_t b = num_to_ull(right);
                    switch (op) {
                    case 0x61: cmp = a < b; break;
                    case 0x62: cmp = a <= b; break;
                    case 0x63: cmp = a > b; break;
                    case 0x64: cmp = a >= b; break;
                    case 0x65: cmp = a == b; break;
                    case 0x66: cmp = a != b; break;
                    }
                } else {
                    int64_t a = num_to_ll(left);
                    int64_t b = num_to_ll(right);
                    switch (op) {
                    case 0x61: cmp = a < b; break;
                    case 0x62: cmp = a <= b; break;
                    case 0x63: cmp = a > b; break;
                    case 0x64: cmp = a >= b; break;
                    case 0x65: cmp = a == b; break;
                    case 0x66: cmp = a != b; break;
                    }
                }
            } else {
                int uns = left.uns || right.uns;
                if (uns) {
                    uint32_t a = (uint32_t)num_to_int(left);
                    uint32_t b = (uint32_t)num_to_int(right);
                    switch (op) {
                    case 0x61: cmp = a < b; break;
                    case 0x62: cmp = a <= b; break;
                    case 0x63: cmp = a > b; break;
                    case 0x64: cmp = a >= b; break;
                    case 0x65: cmp = a == b; break;
                    case 0x66: cmp = a != b; break;
                    }
                } else {
                    int32_t a = num_to_int(left);
                    int32_t b = num_to_int(right);
                    switch (op) {
                    case 0x61: cmp = a < b; break;
                    case 0x62: cmp = a <= b; break;
                    case 0x63: cmp = a > b; break;
                    case 0x64: cmp = a >= b; break;
                    case 0x65: cmp = a == b; break;
                    case 0x66: cmp = a != b; break;
                    }
                }
            }
            return num_int(cmp ? 1 : 0);
        }
        return arith(op, left, right);
    }
}

static Num eval(int node)
{
    if (node <= 0 || cc_err) {
        return num_int(0);
    }
    switch (nodes[node].op) {
    case ND_COMPLIT: {
        Type t = node_type[node];
        complit_prepare(node);
        if (cc_err) return num_int(0);
        if (t.kind == TK_STRUCT && t.dims == 0) {
            return num_struct((int)nodes[node].b);
        }
        if (t.dims > 0) {
            return num_ptr((int)nodes[node].b);
        }
        return mem_load((int)nodes[node].b, &t);
    }
    case ND_NUM:
        if (nodes[node].aux == 1) {
            return num_dbl(node_dbl[node]);
        }
        if (nodes[node].aux == 2) {
            return num_uint((uint32_t)nodes[node].a);
        }
        if (nodes[node].aux == 3) {
            return num_ptr(0);
        }
        if (nodes[node].aux == 4) {
            return num_ll(node_i64[node]);
        }
        if (nodes[node].aux == 5) {
            return num_ull((uint64_t)node_i64[node]);
        }
        return num_int(nodes[node].a);
    case ND_STR:
        return num_ptr(cc_str_to_ptr((int)nodes[node].a));
    case ND_DEREF:
        if (node_type[node].kind == TK_FUNC) {
            return eval(nodes[node].a);
        }
        /* fall through to lvalue load */
    case ND_VAR:
    case ND_INDEX:
    case ND_MEMBER: {
        Lval lv;

        addr_of(node, &lv);
        if (!lv.ok) {
            return num_int(0);
        }
        if (lv.bitwidth > 0) {
            int sid = (int)nodes[node].b;
            int fi = (int)nodes[node].c;

            return num_int(bit_load(lv.addr, sid, fi));
        }
        return mem_load(lv.addr, &lv.type);
    }
    case ND_CAST: {
        Num v = eval((int)nodes[node].a);
        Type *t = &node_type[node];

        if (cc_err) {
            return num_int(0);
        }
        if (t->kind == TK_DBL || t->kind == TK_FLOAT) {
            if (v.kind == NUM_DBL) return v;
            if (v.kind == NUM_PTR) return num_dbl((double)(int32_t)v.d);
            return num_dbl(num_to_double(v));
        }
        if (t->kind == TK_PTR) {
            if (v.kind == NUM_PTR) {
                return v;
            }
            if (v.kind == NUM_STR) {
                return num_ptr(cc_str_to_ptr((int)v.d));
            }
            return num_ptr(num_to_int(v));
        }
        if (t->kind == TK_VOID) {
            return num_int(0);
        }
        if (t->kind == TK_STRUCT) {
            return v;
        }
        if (t->kind == TK_LLONG || t->kind == TK_BITINT) {
            int64_t qv = (v.kind == NUM_DBL) ? (int64_t)v.d : num_to_ll(v);
            uint64_t uv = (uint64_t)qv;

            if (t->kind == TK_BITINT && t->sid > 0 && t->sid < 64) {
                uint64_t mask = (1ULL << t->sid) - 1ULL;
                uv &= mask;
                if (!t->uns && (uv & (1ULL << (t->sid - 1)))) {
                    qv = (int64_t)(uv | ~mask);
                } else {
                    qv = (int64_t)uv;
                }
            }
            return t->uns ? num_ull(uv) : num_ll(qv);
        }
        if (t->kind == TK_SHORT) {
            int32_t sv = (v.kind == NUM_DBL) ? (int32_t)v.d : num_to_int(v);
            if (t->uns) return num_int((int)(uint16_t)sv);
            return num_int((int)(int16_t)sv);
        }
        {
            int32_t iv = (v.kind == NUM_DBL) ? (int32_t)v.d :
                         (v.kind == NUM_INT && v.ll)
                             ? (int32_t)v.i : num_to_int(v);

            if (t->kind == TK_CHAR) {
                unsigned char b = (unsigned char)iv;

                if (t->is_bool) {
                    return num_int(num_truth(v) ? 1 : 0);
                }
                if (t->uns) {
                    return num_int((int)b);
                }
                return num_int((int)(signed char)b);
            }
            if (t->uns) {
                return num_uint((uint32_t)iv);
            }
            return num_int(iv);
        }
    }
    case ND_ADDR: {
        Lval lv;

        addr_of((int)nodes[node].b, &lv);
        return lv.ok ? num_ptr(lv.addr) : num_int(0);
    }
    case ND_ASSIGN: {
        int target = (int)nodes[node].a;
        Num value = eval(nodes[node].b);
        Lval lv;
        char op = (char)nodes[node].aux;

        if (cc_err) {
            return num_int(0);
        }
        addr_of(target, &lv);
        if (!lv.ok) {
            return num_int(0);
        }
        if (op != 0 && op != '=') {
            Num cur = mem_load(lv.addr, &lv.type);

            if (cc_err) {
                return num_int(0);
            }
            value = arith(op, cur, value);
            if (cc_err) {
                return num_int(0);
            }
        }
        if (lv.bitwidth > 0) {
            int sid = (int)nodes[target].b;
            int fi = (int)nodes[target].c;

            bit_store(lv.addr, sid, fi, value);
            return num_int(num_to_int(value) &
                           (int32_t)((1u << lv.bitwidth) - 1));
        }
        mem_store(lv.addr, &lv.type, value);
        return mem_load(lv.addr, &lv.type);
    }
    case ND_BIN:
        return eval_binary(node);
    case ND_UN: {
        char op = (char)nodes[node].a;

        if (op == 1 || op == 2) { /* prefix ++ / -- */
            Lval lv;
            Num one = num_int(op == 1 ? 1 : -1);

            addr_of((int)nodes[node].b, &lv);
            if (!lv.ok) {
                return num_int(0);
            }
            {
                Num cur = mem_load(lv.addr, &lv.type);
                Num nv = arith('+', cur, one);

                mem_store(lv.addr, &lv.type, nv);
                return mem_load(lv.addr, &lv.type);
            }
        }
        {
            Num v = eval(nodes[node].b);

            if (op == '-') {
                if (v.kind == NUM_DBL) {
                    return num_dbl(-v.d);
                }
                if (v.kind == NUM_PTR) {
                    return num_ptr(-(int32_t)v.d);
                }
                if (v.kind == NUM_INT && v.ll) {
                    return v.uns ? num_ull((uint64_t)0 - (uint64_t)v.i)
                                 : num_ll(-v.i);
                }
                return num_int(-num_to_int(v));
            }
            if (op == '!') {
                return num_int(num_truth(v) ? 0 : 1);
            }
            if (op == '~') {
                if (v.kind == NUM_INT && v.ll) {
                    return v.uns ? num_ull(~(uint64_t)v.i)
                                 : num_ll(~v.i);
                }
                return num_int(~num_to_int(v));
            }
            return v;
        }
    }
    case ND_POST: {
        Lval lv;
        Num old;
        Num one = num_int(nodes[node].aux == 1 ? 1 : -1);

        addr_of((int)nodes[node].a, &lv);
        if (!lv.ok) {
            return num_int(0);
        }
        old = mem_load(lv.addr, &lv.type);
        mem_store(lv.addr, &lv.type, arith('+', old, one));
        return old;
    }
    case ND_CALL:
        return call_node(node);
    case ND_FUNCPTR:
        return num_ptr((int32_t)nodes[node].a + 1);
    case ND_CALLPTR: {
        int slot = (int)nodes[node].a;
        int is_global = (int)nodes[node].aux;
        int nargs = (int)nodes[node].c;
        Num fn = mem_load(slot_addr(slot, is_global),
                          slot_type(slot, is_global));
        Num args[CC_MAX_PARAMS];
        int arg = (int)nodes[node].b;
        int n = 0;

        (void)nargs;
        while (arg != 0 && n < CC_MAX_PARAMS) {
            args[n++] = eval(nodes[arg].a);
            arg = nodes[arg].b;
        }
        if (fn.kind != NUM_PTR) {
            cc_fail("call through a non-function pointer");
            return num_int(0);
        }
        if ((int32_t)fn.d == 0) {
            cc_fail("call through a null function pointer");
            return num_int(0);
        }
        return call_index((int)fn.d - 1, n, args);
    }
    case ND_CALLPTR_EXPR: {
        Num fn = eval(nodes[node].a);
        Num args[CC_MAX_PARAMS];
        int arg = (int)nodes[node].b;
        int n = 0;

        while (arg != 0 && n < CC_MAX_PARAMS) {
            args[n++] = eval(nodes[arg].a);
            arg = nodes[arg].b;
        }
        if (fn.kind != NUM_PTR) {
            cc_fail("call through a non-function pointer");
            return num_int(0);
        }
        if ((int32_t)fn.d == 0) {
            cc_fail("call through a null function pointer");
            return num_int(0);
        }
        return call_index((int)fn.d - 1, n, args);
    }
    case ND_COND: {
        Num c = eval(nodes[node].a);

        return eval(num_truth(c) ? nodes[node].b : nodes[node].c);
    }
    default:
        break;
    }
    return num_int(0);
}

/* exec() returns 0 = fell through, 1 = break, 2 = continue, 3 = return */
static int exec_block(int list);

static int exec_block(int list)
{
    int start = list;

    while (list != 0 && !cc_err) {
        int status = exec(list);

        if (status == 4) {
            int q = start;
            int jump = 0;

            while (q != 0) {
                if (nodes[q].op == ND_LABEL && nodes[q].a == goto_target) {
                    jump = q;
                    break;
                }
                q = nodes[q].d;
            }
            if (jump != 0) {
                goto_pending = 0;
                list = jump;
                continue;
            }
            return 4;
        }
        if (status != 0) {
            return status;
        }
        list = nodes[list].d;
    }
    return 0;
}

static int exec(int node)
{
    if (node <= 0 || cc_err) {
        return 0;
    }
    switch (nodes[node].op) {
    case ND_BLOCK:
        return exec_block(nodes[node].a);
    case ND_EXPR:
        eval(nodes[node].a);
        return 0;
    case ND_DECL: {
        int slot = (int)nodes[node].a;
        int is_global = (int)nodes[node].b;
        int dims = (int)nodes[node].aux;
        Type t;
        Type *slotp;
        int *ap;
        int d;
        int size;
        int addr;
        int old_addr;
        int old_size = 0;

        if (dims > 0 && depth <= 0 && !is_global) {
            cc_fail("array declared outside a function");
            return 0;
        }
        if (is_global) {
            if (slot < 0 || slot >= nglobals) {
                cc_fail("bad global");
                return 0;
            }
            t = global_type[slot];
            slotp = &global_type[slot];
            ap = &global_addr[slot];
        } else {
            if (depth <= 0 || slot < 0 || slot >= CC_MAX_VARS) {
                cc_fail("bad variable");
                return 0;
            }
            t = var_type[frame_func[depth - 1]][slot];
            slotp = &frames[depth - 1].types[slot];
            ap = &frames[depth - 1].addr[slot];
        }

        /* Extents are expressions, so work them out now. */
        for (d = 0; d < dims; d++) {
            int e = node_extra[node][d];
            int n;
            if (e == 0) {
                n = (int)t.dim[d];
            } else {
                n = (int)num_to_int(eval(e));
            }

            if (cc_err) {
                return 0;
            }
            if (n <= 0 || n > 4096) {
                cc_fail("array size out of range (1..4096)");
                return 0;
            }
            t.dim[d] = (short)n;
        }
        t.dims = (signed char)dims;
        size = type_size(&t);
        if (size <= 0) {
            cc_fail("bad type size");
            return 0;
        }

        old_addr = *ap;
        if (old_addr != 0) {
            old_size = type_size(slotp);
        }
        if (!is_global && nodes[node].e == 1) {
            int fi = frame_func[depth - 1];
            addr = static_local_addr[fi][slot];
            if (addr == 0) {
                if (static_used + size > CC_STATIC_LIMIT) {
                    cc_fail("out of static memory");
                    return 0;
                }
                addr = static_used;
                static_used += size;
                memset(cc_mem + addr, 0, size);
                static_local_addr[fi][slot] = addr;
                *slotp = t;
                frames[depth - 1].types[slot] = t;
                frames[depth - 1].addr[slot] = addr;
                if (nodes[node].c != 0) {
                    /* initialise a static local exactly once */
                    if (t.dims > 0) {
                        int k = 0, total = 1, dd;
                        for (dd = 0; dd < t.dims; dd++) total *= t.dim[dd];
                        init_fill(addr, &t, (int)nodes[node].c, &k, total);
                    } else if (t.kind == TK_STRUCT &&
                               nodes[nodes[node].c].op == ND_INITLIST) {
                        init_struct(addr, t.sid, (int)nodes[node].c);
                    } else {
                        Num v = eval((int)nodes[node].c);
                        if (!cc_err) mem_store(addr, &t, v);
                    }
                }
            } else {
                *slotp = t;
                frames[depth - 1].types[slot] = t;
                frames[depth - 1].addr[slot] = addr;
            }
            if (cc_err) return 0;
            return 0;
        }
        if (old_addr == 0 || old_size != size) {
            if (is_global) {
                if (static_used + size > CC_STATIC_LIMIT) {
                    cc_fail("out of static memory");
                    return 0;
                }
                addr = static_used;
                static_used += size;
            } else {
                if (stack_used + size > CC_STACK_END) {
                    cc_fail("out of stack memory");
                    return 0;
                }
                addr = stack_used;
                stack_used += size;
            }
            *ap = addr;
            memset(cc_mem + addr, 0, size);
        } else {
            addr = old_addr;
        }
        *slotp = t;

        if (nodes[node].c != 0) {
            Lval lv;
            memset(cc_mem + addr, 0, size);
            lv.addr = addr;
            lv.type = t;
            lv.ok = 1;
            if (t.dims > 0) {
                int total = 1;
                int k = 0;

                for (d = 0; d < t.dims; d++) {
                    total *= t.dim[d];
                }
                init_fill(addr, &t, (int)nodes[node].c, &k, total);
                if (cc_err) {
                    return 0;
                }
            } else if (t.kind == TK_STRUCT) {
                int c = (int)nodes[node].c;

                if (c != 0 && nodes[c].op == ND_INITLIST) {
                    init_struct(addr, t.sid, c);
                } else {
                    Num v = eval(c);

                    if (!cc_err) {
                        mem_store(addr, &t, v);
                    }
                }
            } else {
                Num v = eval((int)nodes[node].c);

                if (!cc_err) {
                    mem_store(addr, &t, v);
                }
            }
        }
        return 0;
    }
    case ND_IF:
        if (num_truth(eval(nodes[node].a))) {
            return exec(nodes[node].b);
        }
        return nodes[node].c ? exec(nodes[node].c) : 0;
    case ND_WHILE:
        while (num_truth(eval(nodes[node].a)) && !cc_err) {
            int status = exec(nodes[node].b);

            if (status == 1) {
                break;
            }
            if (status == 3 || status == 4) {
                return status;
            }
        }
        return 0;
    case ND_DOWHILE: {
        int status;

        do {
            status = exec(nodes[node].a);
            if (status == 1) {
                return 0;       /* break exits the do-while */
            }
            if (status == 3 || status == 4) {
                return status;  /* return / goto propagates */
            }
            /* status 2 (continue) falls through to the condition. */
        } while (num_truth(eval(nodes[node].b)) && !cc_err);
        return 0;
    }
    case ND_FOR: {
        int status;

        if (nodes[node].a) {
            exec(nodes[node].a);
        }
        while (!cc_err) {
            if (nodes[node].b && !num_truth(eval(nodes[node].b))) {
                break;
            }
            status = exec(nodes[node].e);
            if (status == 1) {
                break;
            }
            if (status == 3 || status == 4) {
                return status;
            }
            if (nodes[node].c) {
                eval(nodes[node].c);
            }
        }
        return 0;
    }
    case ND_SWITCH: {
        Num sv = eval(nodes[node].a);
        int val = num_to_int(sv);
        int body = (int)nodes[node].b;
        int list;
        int p;
        int match = 0;
        int dflt = 0;
        int start;
        int st;

        if (cc_err) {
            return 0;
        }
        if (body > 0 && nodes[body].op == ND_BLOCK) {
            list = (int)nodes[body].a;
        } else {
            list = body;
        }
        for (p = list; p != 0; p = (int)nodes[p].d) {
            if (nodes[p].op == ND_CASE) {
                if (nodes[p].aux == 1) {
                    dflt = p;
                } else if (nodes[p].a == val && match == 0) {
                    match = p;
                }
            }
        }
        start = match ? match : dflt;
        if (start == 0) {
            return 0;
        }
        st = exec_block(start);
        if (st == 1) {
            return 0;       /* break exits the switch */
        }
        return st;          /* continue/return propagate */
    }
    case ND_CASE:
        return 0;
    case ND_LABEL:
        return nodes[node].b ? exec(nodes[node].b) : 0;
    case ND_GOTO:
        goto_pending = 1;
        goto_target = (int)nodes[node].a;
        return 4;
    case ND_RETURN:
        return_value = nodes[node].a ? eval(nodes[node].a) : num_int(0);
        flow = 3;
        return 3;
    case ND_BREAK:
        return 1;
    case ND_CONTINUE:
        return 2;
    case ND_EMPTY:
        return 0;
    default:
        eval(node);
        return 0;
    }
}

/* ---- printf ----------------------------------------------------------- */

static char cc_cap_buf[256];
static char *cc_cap_ob;
static int cc_cap_op, cc_cap_oc;
static void cc_cap_begin(void)
{
    cc_cap_ob = cc_out_buf;
    cc_cap_op = cc_out_pos;
    cc_cap_oc = cc_out_cap;
    cc_out_buf = cc_cap_buf;
    cc_out_pos = 0;
    cc_out_cap = 256;
}
static int cc_cap_end(void)
{
    int n = cc_out_pos;
    cc_out_buf = cc_cap_ob;
    cc_out_pos = cc_cap_op;
    cc_out_cap = cc_cap_oc;
    if (n > 255) n = 255;
    cc_cap_buf[n] = 0;
    return n;
}
static void cc_pad_out(const char *s, int len, int width, int left, char pad)
{
    int fill = width - len;
    int i;
    if (fill < 0) fill = 0;
    if (left) {
        for (i = 0; i < len; i++) cc_char(s[i]);
        while (fill-- > 0) cc_char(' ');
    } else if (pad == '0' && len > 0 && s[0] == '-') {
        cc_char('-');
        while (fill-- > 0) cc_char('0');
        for (i = 1; i < len; i++) cc_char(s[i]);
    } else {
        while (fill-- > 0) cc_char(pad == '0' && s[0] == '-' ? ' ' : pad);
        for (i = 0; i < len; i++) cc_char(s[i]);
    }
}

static void do_printf(int nargs, const Num *args)
{
    const char *fmt;
    int argi = 1;

    if (nargs < 1 ||
        (args[0].kind != NUM_STR && args[0].kind != NUM_PTR)) {
        return;
    }
    fmt = cc_cstr(args[0]);

    while (*fmt) {
        if (*fmt != '%') {
            cc_char(*fmt++);
            continue;
        }
        fmt++;
        {
            char pad = ' ';
            int width = 0;
            int prec = 6;
            int has_prec = 0;
            int left = 0;

            if (*fmt == '-') {
                left = 1;
                fmt++;
            }
            if (*fmt == '0') {
                pad = '0';
                fmt++;
            }
            while (*fmt >= '0' && *fmt <= '9') {
                width = width * 10 + (*fmt - '0');
                fmt++;
            }
            if (*fmt == '.') {
                prec = 0;
                has_prec = 1;
                fmt++;
                while (*fmt >= '0' && *fmt <= '9') {
                    prec = prec * 10 + (*fmt - '0');
                    fmt++;
                }
                if (prec > 64) {
                    prec = 64;
                }
            }
            (void)left;
            /* length modifiers: %ld %lu %llx %hd ... */
            {
                int is_ll = 0;

                while (*fmt == 'l' || *fmt == 'h' || *fmt == 'L' ||
                       *fmt == 'j' || *fmt == 'z' || *fmt == 't') {
                    if (*fmt == 'l') {
                        fmt++;
                        if (*fmt == 'l') {
                            is_ll = 1;
                            fmt++;
                        }
                    } else {
                        fmt++;
                    }
                }
                switch (*fmt) {
                case 'd':
                case 'i':
                case 'u':
                case 'o':
                case 'x':
                case 'X': {
                    int base = (*fmt=='o')?8:((*fmt=='x'||*fmt=='X')?16:10);
                    int unsg = (*fmt!='d' && *fmt!='i');
                    int64_t vv;
                    if (argi < nargs) {
                        vv = is_ll ? num_to_ll(args[argi]) : (unsg ? (int64_t)num_to_ull(args[argi]) : (int64_t)num_to_int(args[argi]));
                        argi++;
                    } else vv = 0;
                    if (left || (width > 0 && (*fmt=='X'))) {
                        int n;
                        cc_cap_begin();
                        if (is_ll) out_num64(vv, base, 0, ' ', unsg);
                        else if (unsg) out_num_u((uint32_t)vv, base, 0, ' ');
                        else out_num((int32_t)vv, base, 0, ' ');
                        n = cc_cap_end();
                        if (*fmt=='X') { int z; for (z=0; z<n; z++) { char c2=cc_cap_buf[z]; if (c2>='a'&&c2<='f') cc_cap_buf[z]=(char)(c2-'a'+'A'); } }
                        cc_pad_out(cc_cap_buf, n, width, left, pad);
                    } else if (is_ll) {
                        out_num64(vv, base, width, pad, unsg);
                    } else if (unsg) {
                        out_num_u((uint32_t)vv, base, width, pad);
                    } else {
                        out_num((int32_t)vv, base, width, pad);
                    }
                    break;
                }
                case 'e':
                case 'E':
                case 'g':
                case 'G':
                case 'f':
                case 'F': {
                    double dv = argi < nargs ? num_to_double(args[argi++]) : 0.0;
                    int n;
                    cc_cap_begin();
                    if (*fmt == 'e' || *fmt == 'E') out_exp(dv, prec);
                    else if (*fmt == 'g' || *fmt == 'G') out_g(dv, prec);
                    else out_fixed(dv, prec);
                    n = cc_cap_end();
                    if (*fmt == 'E' || *fmt == 'G' || *fmt == 'F') { int z; for (z=0; z<n; z++) { char c2=cc_cap_buf[z]; if (c2>='a'&&c2<='f') cc_cap_buf[z]=(char)(c2-'a'+'A'); } }
                    cc_pad_out(cc_cap_buf, n, width, left, pad == '0' ? '0' : ' ');
                    break;
                }
            case 'p': {
                int32_t a = argi < nargs ? num_to_int(args[argi++]) : 0;
                int n;
                cc_cap_begin();
                cc_text("0x");
                out_num(a, 16, 8, '0');
                n = cc_cap_end();
                cc_pad_out(cc_cap_buf, n, width, left, ' ');
                break;
            }
            case 'c': {
                char c1 = (char)(argi < nargs ? num_to_int(args[argi++]) : 0);
                int fill = width > 1 ? width - 1 : 0;
                if (!left) while (fill-- > 0) cc_char(' ');
                cc_char(c1);
                if (left) while (fill-- > 0) cc_char(' ');
                break;
            }
            case 's': {
                if (argi < nargs) {
                    const char *sp = cc_cstr(args[argi++]);
                    int limit = has_prec ? prec : 0x7fffffff;
                    int cnt = 0;
                    while (sp[cnt] && cnt < limit) cnt++;
                    if (has_prec && prec == 0) cnt = 0;
                    cc_pad_out(sp, cnt, width, left, ' ');
                }
                break;
            }
            case '%':
                cc_char('%');
                break;
            case 0:
                return;
            default:
                cc_char('%');
                cc_char(*fmt);
                break;
            }
            }
            if (*fmt) {
                fmt++;
            }
        }
    }
}
/* ---- driver ----------------------------------------------------------- */

static int global_init_list;

/* "struct X {" means a definition, not a variable of struct type. */
static int struct_def_ahead(void)
{
    Lexer save = lex;
    int is_def;

    lex_next(&lex);              /* struct / union */
    if (tok_is("{")) {
        is_def = 1;              /* anonymous: struct { ... } */
    } else {
        lex_next(&lex);          /* tag name */
        is_def = tok_is("{");
    }
    lex = save;
    return is_def;
}

static int enum_def_ahead(void)
{
    Lexer save = lex;
    int is_def;

    lex_next(&lex);              /* enum */
    if (tok_is("{")) {
        is_def = 1;
    } else {
        int guard = 0;
        is_def = 0;
        if (tok_is_id()) lex_next(&lex);   /* optional tag */
        if (tok_is(":")) {
            lex_next(&lex);
            while (guard++ < 8 && !tok_is("{") && !tok_is(";") &&
                   !tok_is(",") && !tok_is(")") && lex.current.type != TK_EOF) {
                lex_next(&lex);
            }
        }
        is_def = tok_is("{");
    }
    lex = save;
    return is_def;
}

/* Look "ahead" tokens into the stream without consuming any. */
static const char *look_text(int ahead)
{
    static char buf[CC_NAME_LEN];
    Lexer tmp = lex;
    int i;

    buf[0] = 0;
    for (i = 0; i < ahead; i++) {
        lex_next(&tmp);
        if (tmp.current.type == TK_EOF) {
            break;
        }
    }
    if (tmp.current.text[0] != 0) {
        int n = 0;

        while (tmp.current.text[n] != 0 && n < CC_NAME_LEN - 1) {
            buf[n] = tmp.current.text[n];
            n++;
        }
        buf[n] = 0;
    }
    return buf;
}

static int struct_parse_body(int sid)
{
    int bf_unit = 0;
    int bf_used = 0;
    int bf_have = 0;
    int max_align = 1;

    while (!tok_is("}") && !cc_err) {
        Type base;
        int first = 1;

        skip_attributes();
        if (tok_is(";")) {
            lex_next(&lex);
            continue;
        }
        if (tok_is("static_assert") || tok_is("_Static_assert")) {
            /* Skip a static assertion inside a struct. */
            int depth = 0;

            while (!cc_err && lex.current.type != TK_EOF) {
                if (tok_is("(")) depth++;
                if (tok_is(")")) {
                    depth--;
                    if (depth == 0) { lex_next(&lex); break; }
                }
                lex_next(&lex);
            }
            if (tok_is(";")) lex_next(&lex);
            continue;
        }
        if (!parse_type_mode(&base, 0)) {
            cc_fail("field type expected");
            return 0;
        }
        /* anonymous struct/union member: "union { ... };"
           The member is stored with an empty name and found recursively. */
        if (tok_is(";")) {
            int fi = structs[sid].nfields;
            int off;

            lex_next(&lex);
            if (base.kind == TK_STRUCT && fi < CC_MAX_FIELDS) {
                if (structs[sid].is_union) {
                    off = 0;
                    if (type_size(&base) > structs[sid].size) {
                        structs[sid].size = type_size(&base);
                    }
                } else {
                    int al = type_align(&base);
                    if (al < 1) al = 1;
                    off = (structs[sid].size + al - 1) / al * al;
                    structs[sid].size = off + type_size(&base);
                }
                if (type_align(&base) > max_align) {
                    max_align = type_align(&base);
                }
                strcpy(structs[sid].fname[fi], "");
                structs[sid].ftype[fi] = base;
                structs[sid].foff[fi] = off;
                structs[sid].bitw[fi] = -1;
                structs[sid].bito[fi] = 0;
                structs[sid].nfields = fi + 1;
                if (base.kind == TK_STRUCT && base.sid >= 0 && base.sid < nstructs) {
                    int inner = base.sid;
                    int ii;
                    for (ii = 0; ii < structs[inner].nfields; ii++) {
                        int nf = structs[sid].nfields;
                        if (nf >= CC_MAX_FIELDS) break;
                        if (structs[inner].fname[ii][0] == 0) continue;
                        strcpy(structs[sid].fname[nf], structs[inner].fname[ii]);
                        structs[sid].ftype[nf] = structs[inner].ftype[ii];
                        structs[sid].foff[nf] = off + structs[inner].foff[ii];
                        structs[sid].bitw[nf] = structs[inner].bitw[ii];
                        structs[sid].bito[nf] = structs[inner].bito[ii];
                        structs[sid].nfields = nf + 1;
                    }
                }
            }
            continue;
        }
        while (!tok_is(";") && !cc_err) {
            Type ft;
            char fname[CC_NAME_LEN];
            int dim_nodes[CC_MAX_DIMS];
            int ndims = 0;
            int is_func = 0;
            int fi;
            int bw = -1;
            int align;
            int off;
            int i;

            if (!first) {
                tok_expect(",");
            }
            first = 0;
            if (!parse_declarator(base, fname, &ft, dim_nodes, &ndims, &is_func)) {
                return 0;
            }
            if (is_func) {
                cc_fail("struct member cannot be a function");
                return 0;
            }
            if (tok_is(":")) {
                lex_next(&lex);
                if (lex.current.type != TK_NUM) {
                    cc_fail("bitfield width must be an integer constant");
                    return 0;
                }
                bw = (int)lex.current.num;
                lex_next(&lex);
                if (ft.kind != TK_INT && ft.kind != TK_SHORT &&
                    ft.kind != TK_CHAR && ft.kind != TK_BITINT &&
                    ft.kind != TK_LLONG) {
                    cc_fail("bitfield type must be an integer type");
                    return 0;
                }
                if (bw < 0 || bw > 32) {
                    cc_fail("bitfield width out of range (0..32)");
                    return 0;
                }
            }
            skip_attributes();
            fi = structs[sid].nfields;
            if (fi >= CC_MAX_FIELDS) {
                cc_fail("too many struct fields");
                return 0;
            }
            strcpy(structs[sid].fname[fi], fname);
            structs[sid].ftype[fi] = ft;
            structs[sid].bitw[fi] = -1;
            structs[sid].bito[fi] = 0;
            if (bw >= 0) {
                if (bw == 0) {
                    /* zero-width bitfield forces alignment of the next unit */
                    bf_have = 0;
                    bf_used = 0;
                    structs[sid].nfields = fi + 1;
                    continue;
                }
                if (!bf_have || bf_used + bw > 32) {
                    bf_unit = (structs[sid].size + 3) & ~3;
                    bf_used = 0;
                    bf_have = 1;
                }
                structs[sid].foff[fi] = bf_unit;
                structs[sid].bito[fi] = bf_used;
                structs[sid].bitw[fi] = bw;
                if (bf_unit + 4 > structs[sid].size) {
                    structs[sid].size = bf_unit + 4;
                }
                if (max_align < 4) {
                    max_align = 4;
                }
                bf_used += bw;
            } else if (structs[sid].is_union) {
                bf_have = 0;
                structs[sid].foff[fi] = 0;
                if (type_size(&ft) > structs[sid].size) {
                    structs[sid].size = type_size(&ft);
                }
            } else {
                /* flexible array member: last field may be T x[] */
                if (ft.dims > 0 && ft.dim[ft.dims - 1] == 0) {
                    /* reject unless it's the last field (checked loosely) */
                }
                align = type_align(&ft);
                if (align < 1) align = 1;
                off = (structs[sid].size + align - 1) / align * align;
                bf_have = 0;
                bf_used = 0;
                structs[sid].foff[fi] = off;
                if (type_size(&ft) > 0) {
                    structs[sid].size = off + type_size(&ft);
                } else {
                    structs[sid].size = off;
                }
            }
            if (type_align(&ft) > max_align) {
                max_align = type_align(&ft);
            }
            (void)i;
            structs[sid].nfields = fi + 1;
            skip_attributes();
        }
        tok_expect(";");
    }
    if (max_align < 1) max_align = 1;
    structs[sid].align = max_align;
    structs[sid].size = (structs[sid].size + max_align - 1) / max_align * max_align;
    return 1;
}

static int new_struct_slot(const char *name, int is_union)
{
    int sid;

    if (nstructs >= CC_MAX_STRUCTS) {
        cc_fail("too many struct types");
        return -1;
    }
    sid = nstructs++;
    strcpy(structs[sid].name, name);
    structs[sid].nfields = 0;
    structs[sid].size = 0;
    structs[sid].align = 1;
    structs[sid].is_union = is_union;
    {
        int k;
        for (k = 0; k < CC_MAX_FIELDS; k++) {
            structs[sid].bitw[k] = -1;
            structs[sid].bito[k] = 0;
            structs[sid].fname[k][0] = 0;
        }
    }
    return sid;
}

/* struct/union specifier.  Current token is "struct" or "union".
   Supports forward declarations, tagged and anonymous definitions. */
static int parse_struct_specifier(Type *out, int is_union)
{
    char name[CC_NAME_LEN];
    int sid;
    int saved_structs = nstructs;

    lex_next(&lex);                    /* struct / union */
    skip_attributes();
    if (tok_is("{")) {
        static int anon_seq;
        char tmp[CC_NAME_LEN];
        int k;

        strcpy(tmp, "__anon");
        /* append a unique decimal suffix */
        {
            int v = anon_seq++;
            char digits[12];
            int nd = 0;
            if (v == 0) digits[nd++] = '0';
            while (v > 0) { digits[nd++] = (char)('0' + v % 10); v /= 10; }
            for (k = 0; k < nd; k++) {
                int pos = (int)strlen(tmp);
                tmp[pos] = digits[nd - 1 - k];
                tmp[pos + 1] = 0;
            }
        }
        sid = new_struct_slot(tmp, is_union);
        if (sid < 0) {
            return 0;
        }
        tok_expect("{");
        if (!struct_parse_body(sid)) {
            return 0;
        }
        tok_expect("}");
        memset(out, 0, sizeof(*out));
        out->kind = TK_STRUCT;
        out->sid = (short)sid;
        return 1;
    }
    if (!tok_is_id()) {
        cc_fail("struct/union tag expected");
        return 0;
    }
    strcpy(name, lex.current.text);
    lex_next(&lex);
    skip_attributes();
    sid = find_struct(name);
    if (sid < 0) {
        sid = new_struct_slot(name, is_union);
        if (sid < 0) {
            return 0;
        }
    }
    if (tok_is("{")) {
        /* Reuse the pre-created placeholder only if it is still empty. */
        if (structs[sid].nfields != 0 || structs[sid].size != 0) {
            cc_fail("redefinition of struct/union");
            return 0;
        }
        tok_expect("{");
        if (!struct_parse_body(sid)) {
            return 0;
        }
        tok_expect("}");
    }
    (void)saved_structs;
    memset(out, 0, sizeof(*out));
    out->kind = TK_STRUCT;
    out->sid = (short)sid;
    return 1;
}

static void parse_struct_def(void)
{
    Type t;
    parse_struct_specifier(&t, tok_is("union"));
}

static void parse_typedef(void)
{
    Type base;

    lex_next(&lex);                    /* typedef */
    if (!parse_type_mode(&base, 0)) {
        cc_fail("bad typedef");
        return;
    }
    for (;;) {
        char alias[CC_NAME_LEN];
        Type t;
        int dim_nodes[CC_MAX_DIMS];
        int ndims = 0;
        int is_func = 0;

        if (!parse_declarator(base, alias, &t, dim_nodes, &ndims, &is_func)) {
            return;
        }
        if (alias[0] == 0) {
            cc_fail("typedef name expected");
            return;
        }
        add_typedef(alias, &t);
        if (cc_err) {
            return;
        }
        if (tok_is(",")) {
            lex_next(&lex);
            continue;
        }
        break;
    }
    tok_expect(";");
}

static int parse_enum_def(void)
{
    int value = -1;

    lex_next(&lex);                    /* enum */
    if (tok_is_id()) {
        lex_next(&lex);                /* optional tag */
    }
    if (tok_is(":")) {
        Type under;
        lex_next(&lex);
        if (!parse_type(&under)) {
            return 0;
        }
    }
    tok_expect("{");
    while (!tok_is("}") && !cc_err) {
        char nm[CC_NAME_LEN];

        tok_expect_id(nm);
        if (cc_err) {
            return 0;
        }
        if (tok_is("=")) {
            int e;

            lex_next(&lex);
            e = parse_assign();
            value = num_to_int(eval(e));
            if (cc_err) {
                return 0;
            }
        } else {
            value++;
        }
        add_enum(nm, value);
        if (tok_is(",")) {
            lex_next(&lex);
            continue;
        }
        break;
    }
    tok_expect("}");
    return 0;
}

static int parse_program(void)
{
    int *global_tail = &global_init_list;

    while (!cc_err && lex.current.type != TK_EOF) {
        skip_attributes();
        if (tok_is(";")) {
            lex_next(&lex);
            continue;
        }
        if (tok_is("_Static_assert") || tok_is("static_assert")) {
            parse_static_assert_decl();
            continue;
        }
        if (tok_is("typedef")) {
            parse_typedef();
            continue;
        }
        if (is_type_start()) {
            char name[CC_NAME_LEN];
            Type base;
            int is_function = 0;
            int top_ce = decl_has_constexpr();

            if (!parse_type_mode(&base, 0)) {
                return -1;
            }
            if (tok_is(";")) {
                lex_next(&lex);
                continue;
            }
            /* Check whether this is a function declaration/definition:
               pointer stars (return type), name, then '('. */
            {
                Lexer save = lex;
                int loops = 0;

                while (tok_is("*") && loops < 8) {
                    lex_next(&lex);
                    loops++;
                    while (is_type_qualifier_word()) lex_next(&lex);
                    skip_attributes();
                }
                if (tok_is_id()) {
                    lex_next(&lex);
                    if (tok_is("(")) {
                        is_function = 1;
                    }
                }
                lex = save;
            }
            if (is_function) {
                Type ret = base;

                while (tok_is("*")) {
                    ret = type_ptr_to(&ret);
                    lex_next(&lex);
                    while (is_type_qualifier_word()) lex_next(&lex);
                    skip_attributes();
                }
                tok_expect_id(name);
                if (cc_err) {
                    return -1;
                }
                {
                    int fi = -1;
                    int k;

                    for (k = 0; k < nfuncs; k++) {
                        if (funcs[k].used && funcs[k].body == 0 &&
                            strcmp(funcs[k].name, name) == 0) {
                            fi = k;
                            break;
                        }
                    }
                    if (fi < 0) {
                        if (nfuncs >= CC_MAX_FUNCS) {
                            cc_fail("too many functions");
                            return -1;
                        }
                        fi = nfuncs++;
                        funcs[fi].used = 0;
                        funcs[fi].body = 0;
                    }
                    parse_function(fi, name, &ret);
                }
            } else {
                int gl = parse_decl_rest(base, 1, 0, 0, top_ce);
                if (gl != 0) {
                    *global_tail = gl;
                    while (nodes[*global_tail].d != 0) {
                        global_tail = &nodes[*global_tail].d;
                    }
                }
            }
            continue;
        }
        cc_fail("function or global expected");
        break;
    }
    return cc_err ? -1 : 0;
}


/* ---- preprocessor: #include, macros, conditionals ---------------------- */

#define CC_PP_DEPTH 4
#define CC_LIB_SIZE 32768
#define CC_PP_SIZE (256 * 1024)

static char cc_pp_out[CC_PP_SIZE];
static uint32_t cc_pp_len;
static uint32_t cc_pp_line = 1;
static int cc_pp_counter;
static int cc_pp_error;
static char cc_lib_src[CC_PP_DEPTH][CC_LIB_SIZE];

static int cc_expand(const char *src, uint32_t len, int depth);
static int cc_expand_raw(const char *src, uint32_t len, int depth);
static int cc_expand_text(const char *src, int len, int depth, uint32_t disabled);

/* #if / #ifdef nesting.  Only the active chain matters, so a small stack is
 * enough; standard C headers rarely nest more than a few levels. */
#define CC_COND_MAX 64
static struct {
    unsigned char parent;
    unsigned char active;
    unsigned char taken;
} pp_cond[CC_COND_MAX];
static int pp_ncond;
static int nmacros;

static int pp_active(void)
{
    return (pp_ncond == 0) ? 1 : (int)pp_cond[pp_ncond - 1].active;
}

static void pp_reset(void)
{
    cc_pp_len = 0;
    cc_pp_error = 0;
    cc_pp_line = 1;
    cc_pp_counter = 0;
    nmacros = 0;
    pp_ncond = 0;
}

/* Case-insensitive compare of a keyword at [src, src+len). */
static int pp_word_eq(const char *src, uint32_t len, const char *want)
{
    uint32_t i = 0;

    while (want[i] != '\0') {
        char a;
        char b = want[i];

        if (i >= len) {
            return 0;
        }
        a = src[i];
        if (a >= 'a' && a <= 'z') {
            a = (char)(a - 32);
        }
        if (b >= 'a' && b <= 'z') {
            b = (char)(b - 32);
        }
        if (a != b) {
            return 0;
        }
        i++;
    }
    return i == len;
}

/* ---- macro table ------------------------------------------------------ */

#define CC_MAX_MACROS 768
#define CC_MACRO_NAME 64
#define CC_MACRO_BODY 384
#define CC_MACRO_PARAMS 16
#define CC_MACRO_PARAM_BUF 160

static char macro_name[CC_MAX_MACROS][CC_MACRO_NAME];
static char macro_body[CC_MAX_MACROS][CC_MACRO_BODY];
static char macro_params[CC_MAX_MACROS][CC_MACRO_PARAM_BUF]; /* "a,b,..." */
static unsigned char macro_func[CC_MAX_MACROS];
static unsigned char macro_nparams[CC_MAX_MACROS];
static unsigned char macro_variadic[CC_MAX_MACROS];

static void pp_add_predefined(void)
{
    static const char *names[10] = {
        "__STDC__", "__STDC_VERSION__", "__STDC_HOSTED__",
        "__DATE__", "__TIME__", "__STDC_UTF_16__", "__STDC_UTF_32__",
        "__STDC_NO_COMPLEX__", "__STDC_IEC_559__", "__STDC_IEC_559_COMPLEX__"
    };
    static const char *bodies[10] = {
        "1", "202311L", "0",
        "\"Jan  1 2026\"", "\"00:00:00\"", "1", "1",
        "1", "1", "1"
    };
    int i;

    for (i = 0; i < 10; i++) {
        if (nmacros >= CC_MAX_MACROS) {
            return;
        }
        strcpy(macro_name[nmacros], names[i]);
        strcpy(macro_body[nmacros], bodies[i]);
        macro_params[nmacros][0] = 0;
        macro_func[nmacros] = 0;
        macro_nparams[nmacros] = 0;
        macro_variadic[nmacros] = 0;
        nmacros++;
    }
}

static int macro_find(const char *name, int len)
{
    int i;

    for (i = 0; i < nmacros; i++) {
        int k = 0;

        while (k < len && macro_name[i][k] != 0 &&
               macro_name[i][k] == name[k]) {
            k++;
        }
        if (k == len && macro_name[i][k] == 0) {
            return i;
        }
    }
    return -1;
}

static int macro_param_index(int mi, const char *name, int len)
{
    const char *p;
    int idx = 0;

    if (!macro_func[mi]) {
        return -1;
    }
    p = macro_params[mi];
    while (*p != '\0') {
        int n = 0;

        while (p[n] != '\0' && p[n] != ',') {
            n++;
        }
        if (n == len) {
            int k = 0;

            while (k < len && p[k] == name[k]) {
                k++;
            }
            if (k == len) {
                return idx;
            }
        }
        p += n;
        if (*p == ',') {
            p++;
        }
        idx++;
    }
    return -1;
}

static void macro_undef(const char *name, int len)
{
    int mi = macro_find(name, len);

    if (mi < 0) {
        return;
    }
    nmacros--;
    if (mi != nmacros) {
        memcpy(macro_name[mi], macro_name[nmacros], CC_MACRO_NAME);
        memcpy(macro_body[mi], macro_body[nmacros], CC_MACRO_BODY);
        memcpy(macro_params[mi], macro_params[nmacros], CC_MACRO_PARAM_BUF);
        macro_func[mi] = macro_func[nmacros];
        macro_nparams[mi] = macro_nparams[nmacros];
        macro_variadic[mi] = macro_variadic[nmacros];
    }
}

/* ---- output helpers --------------------------------------------------- */

static int pp_put(char c)
{
    if (cc_pp_len >= CC_PP_SIZE) {
        cc_pp_error = 2;
        return -1;
    }
    cc_pp_out[cc_pp_len++] = c;
    return 0;
}

/* ---- token/argument helpers for function-like macros ------------------ */

/* Append one character to a local substitution buffer. */
static int pp_tmp_put(char *tmp, int *tlen, int cap, char c)
{
    if (*tlen >= cap - 1) {
        cc_pp_error = 3;
        return -1;
    }
    tmp[(*tlen)++] = c;
    return 0;
}

static void pp_trim(const char **s, int *len)
{
    const char *p = *s;
    int n = *len;

    while (n > 0 && (p[0] == ' ' || p[0] == '\t' || p[0] == '\r')) {
        p++;
        n--;
    }
    while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t' ||
                     p[n - 1] == '\r')) {
        n--;
    }
    *s = p;
    *len = n;
}

/* Parse one macro call's arguments after '(' at position paren_pos.
   Fill arg_start/arg_len, return number of arguments and store the index
   just after ')' into *after_pos. */
static int pp_parse_args(const char *src, int len, int paren_pos,
                         int *arg_start, int *arg_len, int max_args,
                         int *after_pos)
{
    int p = paren_pos + 1;
    int start = p;
    int pdepth = 0;
    int nargs = 0;
    int done = 0;

    while (p < len) {
        char ch = src[p];

        if (ch == '"' || ch == '\'') {
            char q = ch;

            p++;
            while (p < len) {
                if (src[p] == '\\' && p + 1 < len) {
                    p += 2;
                    continue;
                }
                if (src[p] == q) {
                    p++;
                    break;
                }
                p++;
            }
            continue;
        }
        if (ch == '(') {
            pdepth++;
            p++;
            continue;
        }
        if (ch == ')') {
            if (pdepth == 0) {
                int alen = p - start;

                if (alen > 0 || nargs > 0) {
                    if (nargs >= max_args) {
                        cc_pp_error = 3;
                        return -1;
                    }
                    arg_start[nargs] = start;
                    arg_len[nargs] = alen;
                    nargs++;
                }
                p++;
                done = 1;
                break;
            }
            pdepth--;
            p++;
            continue;
        }
        if (ch == ',' && pdepth == 0) {
            if (nargs >= max_args) {
                cc_pp_error = 3;
                return -1;
            }
            arg_start[nargs] = start;
            arg_len[nargs] = p - start;
            nargs++;
            start = p + 1;
            p++;
            continue;
        }
        p++;
    }
    if (!done) {
        cc_pp_error = 3;
        return -1;
    }
    *after_pos = p;
    return nargs;
}

/* Substitute params and # / ## in a function-like macro body, then rescan
   the result.  Arguments are kept raw; the rescan expands them (the standard
   says arguments are macro-expanded before substitution unless used with
   # or ##; doing it during the rescan gives the same result for normal C). */
static int pp_expand_call(int mi, const char *src, int len, int paren_pos,
                          int *after_pos, int depth, uint32_t disabled)
{
    int arg_start[CC_MACRO_PARAMS + 2];
    int arg_len[CC_MACRO_PARAMS + 2];
    const char *arg_ptr[CC_MACRO_PARAMS + 2];
    int nargs;
    int nparams = macro_nparams[mi];
    int fixed = nparams;
    char vabuf[256];
    char expbuf[1024];
    int va_nonempty = 0;
    char tmp[768];
    int exp_used = 0;
    uint32_t raw_mask = 0;
    int tlen = 0;
    const char *body = macro_body[mi];
    int blen;
    int bi;
    int i;
    int after = 0;

    nargs = pp_parse_args(src, len, paren_pos, arg_start, arg_len,
                          CC_MACRO_PARAMS + 1, &after);
    if (nargs < 0) {
        return -1;
    }
    if (macro_variadic[mi]) {
        fixed = nparams - 1;
    } else if (nparams == 1 && nargs == 0) {
        /* F() supplies one empty argument to a one-parameter macro. */
        arg_start[0] = paren_pos + 1;
        arg_len[0] = 0;
        nargs = 1;
    } else if (nparams == 0 && nargs == 1) {
        const char *s = src + arg_start[0];
        int n = arg_len[0];

        pp_trim(&s, &n);
        if (n == 0) {
            nargs = 0;
        }
    }
    if (nargs < fixed) {
        cc_pp_error = 3;
        return -1;
    }
    for (i = 0; i < fixed && i < nargs; i++) {
        const char *s = src + arg_start[i];
        int n = arg_len[i];

        pp_trim(&s, &n);
        arg_ptr[i] = s;
        arg_len[i] = n;
    }
    for (i = fixed; i < nargs && i < CC_MACRO_PARAMS + 2; i++) {
        const char *s = src + arg_start[i];
        int n = arg_len[i];

        pp_trim(&s, &n);
        arg_ptr[i] = s;
        arg_len[i] = n;
    }
    if (macro_variadic[mi]) {
        int vlen = 0;

        for (i = fixed; i < nargs; i++) {
            int k;

            if (i > fixed) {
                vabuf[vlen++] = ',';
                vabuf[vlen++] = ' ';
            }
            for (k = 0; k < arg_len[i]; k++) {
                if (vlen >= (int)sizeof(vabuf) - 1) {
                    cc_pp_error = 3;
                    return -1;
                }
                vabuf[vlen++] = arg_ptr[i][k];
            }
        }
        vabuf[vlen] = '\0';
        va_nonempty = vlen > 0;
        arg_ptr[fixed] = vabuf;
        arg_len[fixed] = vlen;
        nargs = fixed + 1;
    } else if (nargs != nparams) {
        cc_pp_error = 3;
        return -1;
    }

    /* In standard C an argument is macro-expanded before substitution,
       except when it is the operand of # (stringize) or ## (paste). */
    blen = (int)strlen(body);
    for (bi = 0; bi < blen; bi++) {
        char ch = body[bi];

        if (ch == '"' || ch == '\'') {
            char q = ch;

            bi++;
            while (bi < blen) {
                if (body[bi] == '\\' && bi + 1 < blen) {
                    bi += 2;
                    continue;
                }
                if (body[bi] == q) {
                    break;
                }
                bi++;
            }
            continue;
        }
        if (ch == '#' && bi + 1 < blen && body[bi + 1] == '#') {
            raw_mask = 0xffu; /* conservative: paste sees raw arguments */
            break;
        }
        if (ch == '#' && !(bi + 1 < blen && body[bi + 1] == '#')) {
            int q = bi + 1;
            int qs;
            int qe;
            int pi;

            while (q < blen && (body[q] == ' ' || body[q] == '\t')) {
                q++;
            }
            qs = q;
            while (q < blen && (is_alnum((unsigned char)body[q]) ||
                                body[q] == '_')) {
                q++;
            }
            qe = q;
            pi = (qe > qs) ? macro_param_index(mi, body + qs, qe - qs) : -1;
            if (pi >= 0) {
                raw_mask |= (1u << pi);
            }
        }
    }
    for (i = 0; i < nargs; i++) {
        if ((raw_mask & (1u << i)) != 0) {
            continue;
        }
        {
            uint32_t saved = cc_pp_len;
            int elen;
            int k;

            if (cc_expand_text(arg_ptr[i], arg_len[i], depth + 1,
                               disabled | (1u << mi)) != 0) {
                cc_pp_len = saved;
                return -1;
            }
            elen = (int)(cc_pp_len - saved);
            if (exp_used + elen >= (int)sizeof(expbuf) - 1) {
                cc_pp_len = saved;
                cc_pp_error = 3;
                return -1;
            }
            for (k = 0; k < elen; k++) {
                expbuf[exp_used + k] = cc_pp_out[saved + (uint32_t)k];
            }
            cc_pp_len = saved;
            arg_ptr[i] = expbuf + exp_used;
            arg_len[i] = elen;
            exp_used += elen;
        }
    }

    bi = 0;
    while (bi < blen) {
        char ch = body[bi];

        if (ch == '"' || ch == '\'') {
            char q = ch;

            if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp), ch) != 0) {
                return -1;
            }
            bi++;
            while (bi < blen) {
                if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp), body[bi]) != 0) {
                    return -1;
                }
                if (body[bi] == '\\' && bi + 1 < blen) {
                    bi++;
                    if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp),
                                   body[bi]) != 0) {
                        return -1;
                    }
                    bi++;
                    continue;
                }
                if (body[bi] == q) {
                    bi++;
                    break;
                }
                bi++;
            }
            continue;
        }
        if (ch == '#') {
            if (bi + 1 < blen && body[bi + 1] == '#') {
                /* token paste: drop the operator and any surrounding gaps */
                while (tlen > 0 &&
                       (tmp[tlen - 1] == ' ' || tmp[tlen - 1] == '\t')) {
                    tlen--;
                }
                bi += 2;
                while (bi < blen && (body[bi] == ' ' || body[bi] == '\t')) {
                    bi++;
                }
                continue;
            }
            {
                int q = bi + 1;
                int qs;
                int qe;
                int pi;

                while (q < blen && (body[q] == ' ' || body[q] == '\t')) {
                    q++;
                }
                qs = q;
                while (q < blen && (is_alnum((unsigned char)body[q]) ||
                                    body[q] == '_')) {
                    q++;
                }
                qe = q;
                pi = (qe > qs) ? macro_param_index(mi, body + qs, qe - qs)
                               : -1;
                if (pi >= 0 && pi < nargs) {
                    const char *a = arg_ptr[pi];
                    int al = arg_len[pi];
                    int k;

                    if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp), '"') != 0) {
                        return -1;
                    }
                    {
                        int prev_ws = 0;
                        for (k = 0; k < al; k++) {
                            if (a[k] == ' ' || a[k] == '\t') {
                                if (!prev_ws && tlen > 0) {
                                    if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp), ' ') != 0) return -1;
                                }
                                prev_ws = 1;
                                continue;
                            }
                            prev_ws = 0;
                            if (a[k] == '"' || a[k] == '\\') {
                                if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp), '\\') != 0) return -1;
                            }
                            if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp), a[k]) != 0) return -1;
                        }
                    }
                    if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp), '"') != 0) {
                        return -1;
                    }
                    bi = qe;
                    continue;
                }
                if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp), '#') != 0) {
                    return -1;
                }
                bi++;
                continue;
            }
        }
        if (is_alpha((unsigned char)ch) || ch == '_') {
            int q = bi;
            int pi;

            while (q < blen && (is_alnum((unsigned char)body[q]) ||
                                body[q] == '_')) {
                q++;
            }
            if (q - bi == 10 && strncmp(body + bi, "__VA_OPT__", 10) == 0 &&
                q < blen && body[q] == '(') {
                int p2 = q + 1;
                int dep = 1;
                int cs = p2;
                while (p2 < blen && dep > 0) {
                    if (body[p2] == '(') dep++;
                    else if (body[p2] == ')') dep--;
                    if (dep > 0) p2++;
                }
                if (va_nonempty) {
                    int k;
                    for (k = cs; k < p2; k++) {
                        if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp), body[k]) != 0) {
                            return -1;
                        }
                    }
                }
                bi = (p2 < blen) ? p2 + 1 : p2;
                continue;
            }
            pi = macro_param_index(mi, body + bi, q - bi);
            if (pi >= 0 && pi < nargs) {
                int k;

                for (k = 0; k < arg_len[pi]; k++) {
                    if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp),
                                   arg_ptr[pi][k]) != 0) {
                        return -1;
                    }
                }
            } else {
                int k;

                for (k = bi; k < q; k++) {
                    if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp),
                                   body[k]) != 0) {
                        return -1;
                    }
                }
            }
            bi = q;
            continue;
        }
        if (pp_tmp_put(tmp, &tlen, (int)sizeof(tmp), ch) != 0) {
            return -1;
        }
        bi++;
    }
    tmp[tlen] = '\0';
    *after_pos = after;
    return cc_expand_text(tmp, tlen, depth + 1, disabled | (1u << mi));
}

/* Expand macros inside a text fragment straight into cc_pp_out.  String and
   char literals are copied verbatim so a macro name inside "..." is untouched.
   disabled remembers macros currently being replaced so a macro does not
   expand itself forever (the standard "no recursive re-expansion" rule). */
static int cc_expand_text(const char *src, int len, int depth, uint32_t disabled)
{
    int i = 0;

    while (i < len) {
        char c = src[i];

        if (c == '"' || c == '\'') {
            char q = c;

            if (pp_put(c) != 0) {
                return -1;
            }
            i++;
            while (i < len) {
                char ch = src[i];

                if (pp_put(ch) != 0) {
                    return -1;
                }
                i++;
                if (ch == '\\' && i < len) {
                    if (pp_put(src[i]) != 0) {
                        return -1;
                    }
                    i++;
                } else if (ch == q) {
                    break;
                }
            }
            continue;
        }

        if (is_alpha((unsigned char)c) || c == '_') {
            int start = i;
            int j;
            int mi;

            while (i < len &&
                   (is_alnum((unsigned char)src[i]) || src[i] == '_')) {
                i++;
            }
            {
                int wlen = i - start;
                if (wlen == 8 && strncmp(src + start, "__LINE__", 8) == 0) {
                    char nb[16];
                    int nn = 0, v = (int)cc_pp_line;
                    char rev[16];
                    int rn = 0;
                    if (v == 0) nb[nn++] = '0';
                    while (v > 0 && rn < 15) { rev[rn++] = (char)('0' + v % 10); v /= 10; }
                    while (rn > 0) nb[nn++] = rev[--rn];
                    for (rn = 0; rn < nn; rn++) if (pp_put(nb[rn]) != 0) return -1;
                    continue;
                }
                if (wlen == 8 && strncmp(src + start, "__FILE__", 8) == 0) {
                    const char *fn = "\"input.c\"";
                    int k;
                    for (k = 0; fn[k]; k++) if (pp_put(fn[k]) != 0) return -1;
                    continue;
                }
                if (wlen == 11 && strncmp(src + start, "__COUNTER__", 11) == 0) {
                    char nb[16];
                    int nn = 0, v = cc_pp_counter++;
                    char rev[16];
                    int rn = 0;
                    if (v == 0) nb[nn++] = '0';
                    while (v > 0 && rn < 15) { rev[rn++] = (char)('0' + v % 10); v /= 10; }
                    while (rn > 0) nb[nn++] = rev[--rn];
                    for (rn = 0; rn < nn; rn++) if (pp_put(nb[rn]) != 0) return -1;
                    continue;
                }
            }
            mi = macro_find(src + start, i - start);
            if (mi >= 0 && depth < 16 &&
                (disabled & (1u << mi)) == 0) {
                if (!macro_func[mi]) {
                    int blen = (int)strlen(macro_body[mi]);

                    if (cc_expand_text(macro_body[mi], blen, depth + 1,
                                       disabled | (1u << mi)) != 0) {
                        return -1;
                    }
                    continue;
                }
                {
                    int p = i;

                    while (p < len && (src[p] == ' ' || src[p] == '\t')) {
                        p++;
                    }
                    if (p < len && src[p] == '(') {
                        int after = 0;

                        if (pp_expand_call(mi, src, len, p, &after,
                                           depth, disabled) != 0) {
                            return -1;
                        }
                        i = after;
                        continue;
                    }
                }
            }
            for (j = start; j < i; j++) {
                if (pp_put(src[j]) != 0) {
                    return -1;
                }
            }
            continue;
        }
        if (pp_put(c) != 0) {
            return -1;
        }
        i++;
    }
    return 0;
}

/* ---- #if expression evaluator ----------------------------------------- */

typedef struct {
    const char *p;
    const char *end;
    int err;
    int depth;
    uint32_t disabled;
} CondParser;

static void cp_skip(CondParser *c)
{
    for (;;) {
        while (c->p < c->end &&
               (*c->p == ' ' || *c->p == '\t' || *c->p == '\r')) {
            c->p++;
        }
        if (c->p + 1 < c->end && c->p[0] == '/' && c->p[1] == '/') {
            while (c->p < c->end && *c->p != '\n') {
                c->p++;
            }
            continue;
        }
        if (c->p + 1 < c->end && c->p[0] == '/' && c->p[1] == '*') {
            c->p += 2;
            while (c->p + 1 < c->end &&
                   !(c->p[0] == '*' && c->p[1] == '/')) {
                c->p++;
            }
            if (c->p + 1 < c->end) {
                c->p += 2;
            }
            continue;
        }
        break;
    }
}

static int cp_eval(CondParser *c);
static const char *cc_builtin_header(const char *name);

static int cp_primary(CondParser *c)
{
    cp_skip(c);
    if (c->p >= c->end) {
        c->err = 1;
        return 0;
    }
    if (*c->p == '(') {
        int v;

        c->p++;
        v = cp_eval(c);
        cp_skip(c);
        if (c->p >= c->end || *c->p != ')') {
            c->err = 1;
            return 0;
        }
        c->p++;
        return v;
    }
    if (*c->p == '\'') {
        int v = 0;

        c->p++;
        if (c->p < c->end && *c->p == '\\') {
            c->p++;
            if (c->p < c->end) {
                char e = *c->p++;
                if (e == 'n') v = '\n';
                else if (e == 't') v = '\t';
                else if (e == 'r') v = '\r';
                else if (e == '0') v = 0;
                else v = (unsigned char)e;
            }
        } else if (c->p < c->end) {
            v = (unsigned char)*c->p++;
        }
        if (c->p < c->end && *c->p == '\'') {
            c->p++;
        }
        return v;
    }
    if (*c->p >= '0' && *c->p <= '9') {
        uint32_t v = 0;

        if (c->p + 1 < c->end && c->p[0] == '0' &&
            (c->p[1] == 'x' || c->p[1] == 'X')) {
            c->p += 2;
            while (c->p < c->end) {
                int d = (unsigned char)*c->p;
                int hv;

                if (d >= '0' && d <= '9') hv = d - '0';
                else if (d >= 'a' && d <= 'f') hv = d - 'a' + 10;
                else if (d >= 'A' && d <= 'F') hv = d - 'A' + 10;
                else if (d == '\'') { c->p++; continue; }
                else break;
                v = v * 16u + (uint32_t)hv;
                c->p++;
            }
        } else if (c->p + 1 < c->end && c->p[0] == '0' &&
                   (c->p[1] == 'b' || c->p[1] == 'B')) {
            c->p += 2;
            while (c->p < c->end && (*c->p == '0' || *c->p == '1' || *c->p == '\'')) {
                if (*c->p == '0' || *c->p == '1') v = v * 2u + (uint32_t)(*c->p - '0');
                c->p++;
            }
        } else if (*c->p == '0') {
            c->p++;
            while (c->p < c->end && *c->p >= '0' && *c->p <= '7') {
                v = v * 8u + (uint32_t)(*c->p - '0');
                c->p++;
            }
        } else {
            while (c->p < c->end && ((*c->p >= '0' && *c->p <= '9') || *c->p == '\'')) {
                if (*c->p != '\'') v = v * 10u + (uint32_t)(*c->p - '0');
                c->p++;
            }
        }
        while (c->p < c->end &&
               (*c->p == 'u' || *c->p == 'U' || *c->p == 'l' ||
                *c->p == 'L')) {
            c->p++;
        }
        return (int32_t)v;
    }
    if (is_alpha((unsigned char)*c->p) || *c->p == '_') {
        const char *s = c->p;
        int n;
        int mi;

        while (c->p < c->end &&
               (is_alnum((unsigned char)*c->p) || *c->p == '_')) {
            c->p++;
        }
        n = (int)(c->p - s);
        if (n == 7 && pp_word_eq(s, 7, "defined")) {
            int paren = 0;
            int found;

            cp_skip(c);
            if (c->p < c->end && *c->p == '(') {
                paren = 1;
                c->p++;
                cp_skip(c);
            }
            s = c->p;
            while (c->p < c->end &&
                   (is_alnum((unsigned char)*c->p) || *c->p == '_')) {
                c->p++;
            }
            n = (int)(c->p - s);
            if (n == 0) {
                c->err = 1;
                return 0;
            }
            found = (macro_find(s, n) >= 0);
            if (paren) {
                cp_skip(c);
                if (c->p >= c->end || *c->p != ')') {
                    c->err = 1;
                    return 0;
                }
                c->p++;
            }
            return found;
        }
        if (pp_word_eq(s, (uint32_t)n, "__has_include") ||
            pp_word_eq(s, (uint32_t)n, "__has_c_attribute") ||
            pp_word_eq(s, (uint32_t)n, "__has_builtin") ||
            pp_word_eq(s, (uint32_t)n, "__has_embed")) {
            int kind = pp_word_eq(s, (uint32_t)n, "__has_include") ? 1 :
                       pp_word_eq(s, (uint32_t)n, "__has_c_attribute") ? 2 :
                       pp_word_eq(s, (uint32_t)n, "__has_embed") ? 3 : 4;
            const char *q;
            const char *qs;
            const char *qe;
            cp_skip(c);
            if (c->p >= c->end || *c->p != '(') { c->err = 1; return 0; }
            c->p++;
            q = c->p;
            qs = q;
            while (q < c->end && *q != ')') q++;
            if (q >= c->end) { c->err = 1; return 0; }
            qe = q;
            c->p = q + 1;
            if (kind == 1) {
                while (qe > qs && (qe[-1] == ' ' || qe[-1] == '\t')) qe--;
                /* find first non-space */
                {
                    const char *r = qs;
                    while (r < qe && (*r == ' ' || *r == '\t')) r++;
                    if (r >= qe) return 0;
                    if (*r == '<' || *r == '"') {
                        char close = (*r == '<') ? '>' : '"';
                        char nm[64];
                        int len = 0;
                        r++;
                        while (r < qe && *r != close && len < 63) nm[len++] = *r++;
                        nm[len] = 0;
                        return cc_builtin_header(nm) != 0;
                    }
                }
                return 0;
            }
            if (kind == 3) return 0;
            return 1;
        }
        if (pp_word_eq(s, (uint32_t)n, "true")) return 1;
        if (pp_word_eq(s, (uint32_t)n, "false")) return 0;
        mi = macro_find(s, n);
        if (mi >= 0 && !macro_func[mi] && c->depth < 12 &&
            (c->disabled & (1u << mi)) == 0) {
            CondParser sub;
            int v;

            sub.p = macro_body[mi];
            sub.end = sub.p + strlen(macro_body[mi]);
            sub.err = 0;
            sub.depth = c->depth + 1;
            sub.disabled = c->disabled | (1u << mi);
            v = cp_eval(&sub);
            if (sub.err) {
                c->err = 1;
            }
            return v;
        }
        return 0; /* undefined identifier in #if is 0 */
    }
    c->err = 1;
    return 0;
}

static int cp_unary(CondParser *c)
{
    cp_skip(c);
    if (c->p < c->end) {
        if (*c->p == '!') { c->p++; return !cp_unary(c); }
        if (*c->p == '~') { c->p++; return ~cp_unary(c); }
        if (*c->p == '-') { c->p++; return -cp_unary(c); }
        if (*c->p == '+') { c->p++; return cp_unary(c); }
    }
    return cp_primary(c);
}

static int cp_mul(CondParser *c)
{
    int v = cp_unary(c);

    for (;;) {
        cp_skip(c);
        if (c->p >= c->end) break;
        if (*c->p == '*') { c->p++; v = v * cp_unary(c); }
        else if (*c->p == '/') {
            int r;

            c->p++;
            r = cp_unary(c);
            if (r == 0) { c->err = 1; return 0; }
            v = v / r;
        } else if (*c->p == '%') {
            int r;

            c->p++;
            r = cp_unary(c);
            if (r == 0) { c->err = 1; return 0; }
            v = v % r;
        } else break;
    }
    return v;
}

static int cp_add(CondParser *c)
{
    int v = cp_mul(c);

    for (;;) {
        cp_skip(c);
        if (c->p >= c->end) break;
        if (*c->p == '+') { c->p++; v = v + cp_mul(c); }
        else if (*c->p == '-') { c->p++; v = v - cp_mul(c); }
        else break;
    }
    return v;
}

static int cp_shift(CondParser *c)
{
    int v = cp_add(c);

    for (;;) {
        cp_skip(c);
        if (c->p + 1 < c->end && c->p[0] == '<' && c->p[1] == '<') {
            c->p += 2;
            v = v << (cp_add(c) & 31);
        } else if (c->p + 1 < c->end && c->p[0] == '>' && c->p[1] == '>') {
            c->p += 2;
            v = v >> (cp_add(c) & 31);
        } else break;
    }
    return v;
}

static int cp_rel(CondParser *c)
{
    int v = cp_shift(c);

    for (;;) {
        cp_skip(c);
        if (c->p + 1 < c->end && c->p[0] == '<' && c->p[1] == '=') {
            c->p += 2; v = (v <= cp_shift(c));
        } else if (c->p + 1 < c->end && c->p[0] == '>' && c->p[1] == '=') {
            c->p += 2; v = (v >= cp_shift(c));
        } else if (c->p < c->end && *c->p == '<') {
            c->p++; v = (v < cp_shift(c));
        } else if (c->p < c->end && *c->p == '>') {
            c->p++; v = (v > cp_shift(c));
        } else break;
    }
    return v;
}

static int cp_eq(CondParser *c)
{
    int v = cp_rel(c);

    for (;;) {
        cp_skip(c);
        if (c->p + 1 < c->end && c->p[0] == '=' && c->p[1] == '=') {
            c->p += 2; v = (v == cp_rel(c));
        } else if (c->p + 1 < c->end && c->p[0] == '!' && c->p[1] == '=') {
            c->p += 2; v = (v != cp_rel(c));
        } else break;
    }
    return v;
}

static int cp_band(CondParser *c)
{
    int v = cp_eq(c);

    for (;;) {
        cp_skip(c);
        if (c->p < c->end && *c->p == '&' &&
            !(c->p + 1 < c->end && c->p[1] == '&')) {
            c->p++; v = v & cp_eq(c);
        } else break;
    }
    return v;
}

static int cp_bxor(CondParser *c)
{
    int v = cp_band(c);

    for (;;) {
        cp_skip(c);
        if (c->p < c->end && *c->p == '^') {
            c->p++; v = v ^ cp_band(c);
        } else break;
    }
    return v;
}

static int cp_bor(CondParser *c)
{
    int v = cp_bxor(c);

    for (;;) {
        cp_skip(c);
        if (c->p < c->end && *c->p == '|' &&
            !(c->p + 1 < c->end && c->p[1] == '|')) {
            c->p++; v = v | cp_bxor(c);
        } else break;
    }
    return v;
}

static int cp_land(CondParser *c)
{
    int v = cp_bor(c);

    for (;;) {
        cp_skip(c);
        if (c->p + 1 < c->end && c->p[0] == '&' && c->p[1] == '&') {
            c->p += 2;
            {
                int r = cp_bor(c);

                v = (v && r);
            }
        } else break;
    }
    return v;
}

static int cp_lor(CondParser *c)
{
    int v = cp_land(c);

    for (;;) {
        cp_skip(c);
        if (c->p + 1 < c->end && c->p[0] == '|' && c->p[1] == '|') {
            c->p += 2;
            {
                int r = cp_land(c);

                v = (v || r);
            }
        } else break;
    }
    return v;
}

static int cp_eval(CondParser *c)
{
    int v = cp_lor(c);

    cp_skip(c);
    if (c->p < c->end && *c->p == '?') {
        int t;
        int f;

        c->p++;
        t = cp_eval(c);
        cp_skip(c);
        if (c->p >= c->end || *c->p != ':') {
            c->err = 1;
            return 0;
        }
        c->p++;
        f = cp_eval(c);
        v = v ? t : f;
    }
    return v;
}

static int pp_eval_if(const char *s, uint32_t len)
{
    CondParser c;

    c.p = s;
    c.end = s + len;
    c.err = 0;
    c.depth = 0;
    c.disabled = 0;
    {
        int v = cp_eval(&c);

        cp_skip(&c);
        if (c.p != c.end) {
            c.err = 1;
        }
        return c.err ? 0 : v;
    }
}

/* ---- directive helpers ------------------------------------------------ */

static int pp_is_ident_char(char c)
{
    return is_alnum((unsigned char)c) || c == '_';
}

static void pp_parse_ident(const char *src, uint32_t line_end, uint32_t *pos,
                           uint32_t *start, uint32_t *len)
{
    uint32_t k = *pos;

    while (k < line_end && (src[k] == ' ' || src[k] == '\t')) {
        k++;
    }
    *start = k;
    while (k < line_end && pp_is_ident_char(src[k])) {
        k++;
    }
    *len = k - *start;
    *pos = k;
}

/* Push a conditional frame; returns the new active state. */
static int pp_push_cond(int parent, int cond_true)
{
    int k;

    if (pp_ncond >= CC_COND_MAX) {
        cc_pp_error = 3;
        return 0;
    }
    k = pp_ncond++;
    pp_cond[k].parent = (unsigned char)parent;
    pp_cond[k].active = (unsigned char)(parent && cond_true);
    pp_cond[k].taken = (unsigned char)(parent && cond_true);
    return pp_cond[k].active;
}


/* Built-in standard headers.  They only carry macros / typedefs / comments:
 * the actual library functions are dispatched by name inside the interpreter,
 * so no prototypes (which would consume function slots) are needed. */
static const struct {
    const char *name;
    const char *text;
} cc_builtin_headers[] = {
    {
        "STDARG.H",
        "/* MiniOS cc built-in <stdarg.h> */\n"
        "typedef char *va_list;\n"
        "#define va_start(ap, last) __builtin_va_start(&(ap))\n"
        "#define va_arg(ap, type) (*(type *)__builtin_va_arg(&(ap), (int)sizeof(type)))\n"
        "#define va_end(ap) ((void)0)\n"
        "#define va_copy(d, s) ((d) = (s))\n"
    },
    {
        "STDIO.H",
        "/* MiniOS cc built-in <stdio.h> */\n"
        "#ifndef __MINIOS_SIZE_T\n#define __MINIOS_SIZE_T\ntypedef int size_t;\n#endif\n"
        "typedef int FILE;\n"
        "#define NULL 0\n"
        "#define EOF (-1)\n"
        "#define SEEK_SET 0\n"
        "#define SEEK_CUR 1\n"
        "#define SEEK_END 2\n"
        "#define stdin 0\n#define stdout 1\n#define stderr 2\n"
        "/* printf(fmt,...) puts(s) putchar(c)\n"
        " * sprintf(buf,fmt,...) snprintf(buf,size,fmt,...)\n"
        " * fopen(path,mode) fclose(f) fread(buf,sz,n,f) fwrite(buf,sz,n,f)\n"
        " * fgets(buf,n,f) fputs(s,f) fputc(c,f) feof(f) ftell(f)\n"
        " * fseek(f,off,whence) rewind(f)\n"
        " * mode: \"r\" read, \"w\" write/truncate. */\n"
    },
    {
        "STRING.H",
        "/* MiniOS cc built-in <string.h> */\n"
        "#ifndef __MINIOS_SIZE_T\n#define __MINIOS_SIZE_T\ntypedef int size_t;\n#endif\n"
        "#define NULL 0\n"
        "/* strlen(s) strcpy(d,s) strncpy(d,s,n) strcat(d,s) strncat(d,s,n)\n"
        " * strcmp(a,b) strncmp(a,b,n) strchr(s,c)\n"
        " * memcpy(d,s,n) memmove(d,s,n) memset(p,c,n) memcmp(a,b,n) */\n"
    },
    {
        "STDLIB.H",
        "/* MiniOS cc built-in <stdlib.h> */\n"
        "#ifndef __MINIOS_SIZE_T\n#define __MINIOS_SIZE_T\ntypedef int size_t;\n#endif\n"
        "#define NULL 0\n"
        "#define RAND_MAX 32767\n"
        "#define EXIT_SUCCESS 0\n"
        "#define EXIT_FAILURE 1\n"
        "typedef struct { int quot; int rem; } div_t;\n"
        "typedef struct { long quot; long rem; } ldiv_t;\n"
        "typedef struct { long long quot; long long rem; } lldiv_t;\n"
        "#define MB_CUR_MAX 1\n"
        "/* atoi(s) atof(s) rand() srand(seed) abs(x)\n"
        " * malloc(n) calloc(n,m) realloc(p,n) free(p)\n"
        " * strtol strtoul strtoll strtoull strtod qsort bsearch div ldiv lldiv */\n"
    },
    {
        "CTYPE.H",
        "/* MiniOS cc built-in <ctype.h> */\n"
        "/* isdigit(c) isalpha(c) isalnum(c) toupper(c) tolower(c) */\n"
    },
    {
        "STDINT.H",
        "/* MiniOS cc built-in <stdint.h> */\n"
        "typedef long long int64_t;\n"
        "typedef unsigned long long uint64_t;\n"
        "typedef int int32_t;\n"
        "typedef unsigned int uint32_t;\n"
        "typedef int int16_t;\n"
        "typedef unsigned short uint16_t;\n"
        "typedef char int8_t;\n"
        "typedef unsigned char uint8_t;\n"
        "typedef signed char int_least8_t; typedef unsigned char uint_least8_t;\n"
        "typedef short int_least16_t; typedef unsigned short uint_least16_t;\n"
        "typedef int int_least32_t; typedef unsigned int uint_least32_t;\n"
        "typedef long long int_least64_t; typedef unsigned long long uint_least64_t;\n"
        "typedef signed char int_fast8_t; typedef unsigned char uint_fast8_t;\n"
        "typedef int int_fast16_t; typedef unsigned int uint_fast16_t;\n"
        "typedef int int_fast32_t; typedef unsigned int uint_fast32_t;\n"
        "typedef long long int_fast64_t; typedef unsigned long long uint_fast64_t;\n"
        "typedef int intptr_t; typedef unsigned int uintptr_t;\n"
        "typedef long long intmax_t;\n"
        "typedef unsigned long long uintmax_t;\n"
        "#define INT64_MAX 9223372036854775807LL\n"
        "#define INT64_MIN (-9223372036854775807LL-1)\n"
        "#define UINT64_MAX 18446744073709551615ULL\n"
        "#define INT_LEAST64_MIN INT64_MIN\n"
        "#define INT_LEAST64_MAX INT64_MAX\n"
        "#define UINT_LEAST64_MAX UINT64_MAX\n"
        "#define INTPTR_MAX INT32_MAX\n"
        "#define UINTPTR_MAX UINT32_MAX\n"
        "#define INT8_MAX 127\n"
        "#define INT8_MIN (-128)\n"
        "#define UINT8_MAX 255U\n"
        "#define INT16_MAX 32767\n"
        "#define INT16_MIN (-32768)\n"
        "#define UINT16_MAX 65535U\n"
        "#define INT32_MAX 2147483647\n"
        "#define INT32_MIN (-2147483647-1)\n"
        "#define UINT32_MAX 4294967295U\n"
        "#define SIZE_MAX 4294967295U\n"
        "#define PTRDIFF_MIN (-2147483647-1)\n#define PTRDIFF_MAX 2147483647\n"
        "#define WCHAR_MIN (-2147483647-1)\n#define WCHAR_MAX 2147483647\n"
        "#define WINT_MIN 0U\n#define WINT_MAX 4294967295U\n"
        "#define INT8_WIDTH 8\n#define UINT8_WIDTH 8\n#define INT16_WIDTH 16\n#define UINT16_WIDTH 16\n"
        "#define INT32_WIDTH 32\n#define UINT32_WIDTH 32\n#define INT64_WIDTH 64\n#define UINT64_WIDTH 64\n"
        "#define INTPTR_WIDTH 32\n#define UINTPTR_WIDTH 32\n#define INTMAX_WIDTH 64\n#define UINTMAX_WIDTH 64\n"
        "#define INTPTR_MIN INT32_MIN\n#define INTPTR_MAX INT32_MAX\n"
        "#define INT8_C(x) x\n#define INT16_C(x) x\n#define INT32_C(x) x\n#define INT64_C(x) x##LL\n"
        "#define UINT8_C(x) x\n#define UINT16_C(x) x\n#define UINT32_C(x) x##U\n#define UINT64_C(x) x##ULL\n"
        "#define INTMAX_C(x) x##LL\n#define UINTMAX_C(x) x##ULL\n"
        "#define INT_LEAST8_MIN INT8_MIN\n#define INT_LEAST8_MAX INT8_MAX\n#define INT_LEAST16_MIN INT16_MIN\n#define INT_LEAST16_MAX INT16_MAX\n#define INT_LEAST32_MIN INT32_MIN\n#define INT_LEAST32_MAX INT32_MAX\n"
        "#define UINT_LEAST8_MAX UINT8_MAX\n#define UINT_LEAST16_MAX UINT16_MAX\n#define UINT_LEAST32_MAX UINT32_MAX\n"
        "#define INT_FAST8_MIN INT8_MIN\n#define INT_FAST8_MAX INT8_MAX\n#define INT_FAST16_MIN INT32_MIN\n#define INT_FAST16_MAX INT32_MAX\n#define INT_FAST32_MIN INT32_MIN\n#define INT_FAST32_MAX INT32_MAX\n"
        "#define UINT_FAST8_MAX UINT8_MAX\n#define UINT_FAST16_MAX UINT32_MAX\n#define UINT_FAST32_MAX UINT32_MAX\n"
        "#define INTMAX_MIN INT64_MIN\n#define INTMAX_MAX INT64_MAX\n#define UINTMAX_MAX UINT64_MAX\n"
    },
    {
        "STDBOOL.H",
        "/* MiniOS cc built-in <stdbool.h> (C23: bool/true/false keywords) */\n"
    },
    {
        "LIMITS.H",
        "/* MiniOS cc built-in <limits.h> */\n"
        "#define CHAR_BIT 8\n"
        "#define SCHAR_MAX 127\n"
        "#define SCHAR_MIN (-128)\n"
        "#define UCHAR_MAX 255\n"
        "#define SHRT_MAX 32767\n"
        "#define SHRT_MIN (-32768)\n"
        "#define USHRT_MAX 65535\n"
        "#define INT_MAX 2147483647\n"
        "#define INT_MIN (-2147483647-1)\n"
        "#define UINT_MAX 4294967295U\n"
        "#define LONG_MAX 2147483647L\n"
        "#define LONG_MIN (-2147483647L-1)\n"
        "#define ULONG_MAX 4294967295UL\n"
        "#define LLONG_MAX 9223372036854775807LL\n"
        "#define LLONG_MIN (-9223372036854775807LL-1)\n"
        "#define ULLONG_MAX 18446744073709551615ULL\n"
        "#define CHAR_MIN (-128)\n#define CHAR_MAX 127\n"
        "#define CHAR_WIDTH 8\n#define SCHAR_WIDTH 8\n#define UCHAR_WIDTH 8\n"
        "#define SHRT_WIDTH 16\n#define USHRT_WIDTH 16\n#define INT_WIDTH 32\n#define UINT_WIDTH 32\n"
        "#define LONG_WIDTH 32\n#define ULONG_WIDTH 32\n#define LLONG_WIDTH 64\n#define ULLONG_WIDTH 64\n"
        "#define BOOL_WIDTH 1\n#define SIZE_WIDTH 32\n#define PTRDIFF_WIDTH 32\n"
        "#define MB_LEN_MAX 4\n"
    },
    {
        "STDDEF.H",
        "/* MiniOS cc built-in <stddef.h> */\n"
        "#ifndef __MINIOS_SIZE_T\n#define __MINIOS_SIZE_T\ntypedef int size_t;\n#endif\n"
        "typedef int ptrdiff_t;\n"
        "typedef int wchar_t;\n"
        "typedef typeof(nullptr) nullptr_t;\n"
        "typedef struct { double __d; long long __ll; } max_align_t;\n"
        "#define NULL 0\n"
        "#define unreachable() __builtin_unreachable()\n"
        "#define offsetof(type, member) ((size_t)&(((type *)16)->member) - 16)\n"
    },
    {
        "MATH.H",
        "/* MiniOS cc built-in <math.h> */\n"
        "#define M_PI 3.14159265358979323846\n"
        "#define M_E 2.71828182845904523536\n"
        "#define INFINITY (1.0/0.0)\n"
        "#define NAN (0.0/0.0)\n"
        "#define HUGE_VAL (1.0/0.0)\n#define HUGE_VALF (1.0/0.0)\n"
        "#define M_PI_2 1.57079632679489661923\n#define M_SQRT2 1.41421356237309504880\n"
        "#define isnan(x) __builtin_isnan(x)\n"
        "#define isinf(x) __builtin_isinf(x)\n"
        "#define isfinite(x) __builtin_isfinite(x)\n"
        "#define isnormal(x) __builtin_isnormal(x)\n"
        "#define signbit(x) __builtin_signbit(x)\n"
        "#define fpclassify(x) __builtin_fpclassify(x)\n"
        "#define isgreater(a,b) ((a) > (b))\n"
        "#define isgreaterequal(a,b) ((a) >= (b))\n"
        "#define isless(a,b) ((a) < (b))\n"
        "#define islessequal(a,b) ((a) <= (b))\n"
        "#define islessgreater(a,b) ((a) < (b) || (a) > (b))\n"
        "#define isunordered(a,b) (isnan(a) || isnan(b))\n"
        "#define math_errhandling 0\n"
        "/* sqrt fabs floor ceil pow exp log sin cos tan asin acos atan atan2 sinh cosh tanh */\n"
    },
    {
        "ASSERT.H",
        "/* MiniOS cc built-in <assert.h> */\n"
        "#define assert(e) ((e) ? 0 : __mini_assert_fail(#e))\n"
        "#define static_assert _Static_assert\n"
    },
    {
        "STDALIGN.H",
        "/* MiniOS cc built-in <stdalign.h> */\n"
        "#define alignas _Alignas\n"
        "#define alignof _Alignof\n"
    },
    {
        "STDNORETURN.H",
        "/* MiniOS cc built-in <stdnoreturn.h> */\n"
        "#define noreturn _Noreturn\n"
    },
    {
        "STDATOMIC.H",
        "/* MiniOS cc built-in <stdatomic.h> */\ntypedef _Atomic(int) atomic_int;\ntypedef _Atomic(unsigned int) atomic_uint;\ntypedef _Atomic(long long) atomic_llong;\ntypedef _Atomic(unsigned long long) atomic_ullong;\ntypedef _Atomic(char) atomic_char;\ntypedef _Atomic(short) atomic_short;\ntypedef _Atomic(_Bool) atomic_bool;\ntypedef int atomic_flag;\ntypedef int memory_order;\n#define memory_order_relaxed 0\n#define memory_order_consume 1\n#define memory_order_acquire 2\n#define memory_order_release 3\n#define memory_order_acq_rel 4\n#define memory_order_seq_cst 5\n#define ATOMIC_FLAG_INIT 0\n#define atomic_init(p, v) (*(p) = (v))\n#define atomic_load(p) (*(p))\n#define atomic_load_explicit(p, o) (*(p))\n#define atomic_store(p, v) (*(p) = (v))\n#define atomic_store_explicit(p, v, o) (*(p) = (v))\n#define atomic_fetch_add(p, v) __builtin_atomic_fetch_add((p), (v), (int)sizeof(*(p)))\n#define atomic_fetch_sub(p, v) __builtin_atomic_fetch_sub((p), (v), (int)sizeof(*(p)))\n#define atomic_exchange(p, v) __builtin_atomic_exchange((p), (v), (int)sizeof(*(p)))\n#define atomic_flag_test_and_set(p) ((*(p)) ? 1 : ((*(p)) = 1, 0))\n#define atomic_flag_clear(p) (*(p) = 0)\n#define atomic_thread_fence(o) ((void)0)\n#define atomic_signal_fence(o) ((void)0)\n#define kill_dependency(y) (y)\n\n"
    },
    {
        "STDCKDINT.H",
        "/* MiniOS cc built-in <stdckdint.h> */\n#define __STDC_VERSION_STDCKDINT_H__ 202311L\n#define ckd_add(res, a, b) __builtin_ckd_add((res), (a), (b), (int)sizeof(*(res)), _Generic(*(res), unsigned char:1, unsigned short:1, unsigned int:1, unsigned long:1, unsigned long long:1, _Bool:1, default:0))\n#define ckd_sub(res, a, b) __builtin_ckd_sub((res), (a), (b), (int)sizeof(*(res)), _Generic(*(res), unsigned char:1, unsigned short:1, unsigned int:1, unsigned long:1, unsigned long long:1, _Bool:1, default:0))\n#define ckd_mul(res, a, b) __builtin_ckd_mul((res), (a), (b), (int)sizeof(*(res)), _Generic(*(res), unsigned char:1, unsigned short:1, unsigned int:1, unsigned long:1, unsigned long long:1, _Bool:1, default:0))\n\n"
    },
    {
        "STDBIT.H",
        "/* MiniOS cc built-in <stdbit.h> */\n"
        "#define __STDC_VERSION_STDBIT_H__ 202311L\n"
        "typedef unsigned int stdc_bit_width_t;\n"
        "#define __CC_BITS(x) ((int)sizeof(x) * 8)\n"
        "#define __CC_LZ(x,b) __builtin_clz_w((unsigned long long)(x),(b))\n"
        "#define __CC_TZ(x,b) __builtin_ctz_w((unsigned long long)(x),(b))\n"
        "#define __CC_POP(x,b) __builtin_popcount_w((unsigned long long)(x),(b))\n"
        "#define __CC_LO(x,b) __builtin_leading_ones_w((unsigned long long)(x),(b))\n"
        "#define __CC_TO(x,b) __builtin_trailing_ones_w((unsigned long long)(x),(b))\n"
        "#define stdc_leading_zeros(x) __CC_LZ(x,__CC_BITS(x))\n"
        "#define stdc_leading_zeros_uc(x) __CC_LZ((unsigned char)(x),8)\n"
        "#define stdc_leading_zeros_us(x) __CC_LZ((unsigned short)(x),16)\n"
        "#define stdc_leading_zeros_ui(x) __CC_LZ((unsigned int)(x),32)\n"
        "#define stdc_leading_zeros_ul(x) __CC_LZ((unsigned long)(x),32)\n"
        "#define stdc_leading_zeros_ull(x) __CC_LZ((unsigned long long)(x),64)\n"
        "#define stdc_leading_ones(x) __CC_LO(x,__CC_BITS(x))\n"
        "#define stdc_leading_ones_uc(x) __CC_LO((unsigned char)(x),8)\n"
        "#define stdc_leading_ones_us(x) __CC_LO((unsigned short)(x),16)\n"
        "#define stdc_leading_ones_ui(x) __CC_LO((unsigned int)(x),32)\n"
        "#define stdc_leading_ones_ul(x) __CC_LO((unsigned long)(x),32)\n"
        "#define stdc_leading_ones_ull(x) __CC_LO((unsigned long long)(x),64)\n"
        "#define stdc_trailing_zeros(x) __CC_TZ(x,__CC_BITS(x))\n"
        "#define stdc_trailing_zeros_uc(x) __CC_TZ((unsigned char)(x),8)\n"
        "#define stdc_trailing_zeros_us(x) __CC_TZ((unsigned short)(x),16)\n"
        "#define stdc_trailing_zeros_ui(x) __CC_TZ((unsigned int)(x),32)\n"
        "#define stdc_trailing_zeros_ul(x) __CC_TZ((unsigned long)(x),32)\n"
        "#define stdc_trailing_zeros_ull(x) __CC_TZ((unsigned long long)(x),64)\n"
        "#define stdc_trailing_ones(x) __CC_TO(x,__CC_BITS(x))\n"
        "#define stdc_trailing_ones_uc(x) __CC_TO((unsigned char)(x),8)\n"
        "#define stdc_trailing_ones_us(x) __CC_TO((unsigned short)(x),16)\n"
        "#define stdc_trailing_ones_ui(x) __CC_TO((unsigned int)(x),32)\n"
        "#define stdc_trailing_ones_ul(x) __CC_TO((unsigned long)(x),32)\n"
        "#define stdc_trailing_ones_ull(x) __CC_TO((unsigned long long)(x),64)\n"
        "#define stdc_first_leading_one(x) ((x) ? (__CC_BITS(x) - __CC_LZ(x,__CC_BITS(x))) : 0)\n"
        "#define stdc_first_leading_one_uc(x) ((x) ? (8 - __CC_LZ((unsigned char)(x),8)) : 0)\n"
        "#define stdc_first_leading_one_us(x) ((x) ? (16 - __CC_LZ((unsigned short)(x),16)) : 0)\n"
        "#define stdc_first_leading_one_ui(x) ((x) ? (32 - __CC_LZ((unsigned int)(x),32)) : 0)\n"
        "#define stdc_first_leading_one_ul(x) ((x) ? (32 - __CC_LZ((unsigned long)(x),32)) : 0)\n"
        "#define stdc_first_leading_one_ull(x) ((x) ? (64 - __CC_LZ((unsigned long long)(x),64)) : 0)\n"
        "#define stdc_first_trailing_one(x) ((x) ? (__CC_TZ(x,__CC_BITS(x)) + 1) : 0)\n"
        "#define stdc_first_trailing_one_uc(x) ((x) ? (__CC_TZ((unsigned char)(x),8) + 1) : 0)\n"
        "#define stdc_first_trailing_one_us(x) ((x) ? (__CC_TZ((unsigned short)(x),16) + 1) : 0)\n"
        "#define stdc_first_trailing_one_ui(x) ((x) ? (__CC_TZ((unsigned int)(x),32) + 1) : 0)\n"
        "#define stdc_first_trailing_one_ul(x) ((x) ? (__CC_TZ((unsigned long)(x),32) + 1) : 0)\n"
        "#define stdc_first_trailing_one_ull(x) ((x) ? (__CC_TZ((unsigned long long)(x),64) + 1) : 0)\n"
        "#define stdc_count_ones(x) __CC_POP(x,__CC_BITS(x))\n"
        "#define stdc_count_ones_uc(x) __CC_POP((unsigned char)(x),8)\n"
        "#define stdc_count_ones_us(x) __CC_POP((unsigned short)(x),16)\n"
        "#define stdc_count_ones_ui(x) __CC_POP((unsigned int)(x),32)\n"
        "#define stdc_count_ones_ul(x) __CC_POP((unsigned long)(x),32)\n"
        "#define stdc_count_ones_ull(x) __CC_POP((unsigned long long)(x),64)\n"
        "#define stdc_count_zeros(x) __CC_BITS(x) - __CC_POP(x,__CC_BITS(x))\n"
        "#define stdc_count_zeros_uc(x) 8 - __CC_POP((unsigned char)(x),8)\n"
        "#define stdc_count_zeros_us(x) 16 - __CC_POP((unsigned short)(x),16)\n"
        "#define stdc_count_zeros_ui(x) 32 - __CC_POP((unsigned int)(x),32)\n"
        "#define stdc_count_zeros_ul(x) 32 - __CC_POP((unsigned long)(x),32)\n"
        "#define stdc_count_zeros_ull(x) 64 - __CC_POP((unsigned long long)(x),64)\n"
        "#define stdc_has_single_bit(x) (__CC_POP(x,__CC_BITS(x)) == 1)\n"
        "#define stdc_bit_width(x) (__CC_BITS(x) - __CC_LZ(x,__CC_BITS(x)))\n"
        "#define stdc_bit_floor(x) __builtin_bit_floor((unsigned int)(x))\n"
        "#define stdc_bit_ceil(x) __builtin_bit_ceil((unsigned int)(x))\n"
        "\n"
    },
    {
        "ERRNO.H",
        "/* MiniOS cc built-in <errno.h> */\n#ifndef __MINIOS_ERRNO_DEFINED\n#define __MINIOS_ERRNO_DEFINED\nint errno;\n#endif\n#define EPERM 1\n#define ENOENT 2\n#define EIO 5\n#define ENOMEM 12\n#define EACCES 13\n#define EEXIST 17\n#define EINVAL 22\n#define ERANGE 34\n#define EDOM 33\n\n"
    },
    {
        "FLOAT.H",
        "/* MiniOS cc built-in <float.h> */\n#define FLT_RADIX 2\n#define FLT_MANT_DIG 24\n#define DBL_MANT_DIG 53\n#define LDBL_MANT_DIG 53\n#define FLT_DIG 6\n#define DBL_DIG 15\n#define LDBL_DIG 15\n#define FLT_EPSILON 1.19209290e-7F\n#define DBL_EPSILON 2.2204460492503131e-16\n#define LDBL_EPSILON 2.2204460492503131e-16\n#define FLT_MIN 1.17549435e-38F\n#define DBL_MIN 2.2250738585072014e-308\n#define LDBL_MIN 2.2250738585072014e-308\n#define FLT_MAX 3.40282347e+38F\n#define DBL_MAX 1.7976931348623157e+308\n#define LDBL_MAX 1.7976931348623157e+308\n#define FLT_TRUE_MIN 1.40129846e-45F\n#define DBL_TRUE_MIN 4.9406564584124654e-324\n#define DECIMAL_DIG 17\n#define FLT_DECIMAL_DIG 9\n#define DBL_DECIMAL_DIG 17\n#define FLT_ROUNDS 1\n#define FLT_EVAL_METHOD 0\n#define FLT_HAS_SUBNORM 1\n#define DBL_HAS_SUBNORM 1\n\n"
    },
    {
        "TIME.H",
        "/* MiniOS cc built-in <time.h> */\ntypedef long long time_t;\ntypedef long long clock_t;\ntypedef int clockid_t;\nstruct tm {\n  int tm_sec; int tm_min; int tm_hour; int tm_mday; int tm_mon;\n  int tm_year; int tm_wday; int tm_yday; int tm_isdst;\n};\n#define CLOCKS_PER_SEC 1000000\n#define TIME_UTC 1\n#define NULL 0\n/* time(p) clock() difftime(t1,t0) localtime(p) gmtime(p) mktime(tm) asctime(tm) ctime(p) */\n\n"
    },
    {
        "WCHAR.H",
        "/* MiniOS cc built-in <wchar.h> */\n#ifndef __MINIOS_SIZE_T\n#define __MINIOS_SIZE_T\ntypedef int size_t;\n#endif\ntypedef int wchar_t;\ntypedef unsigned int wint_t;\ntypedef struct { int __count; int __value; } mbstate_t;\n#define WEOF 4294967295U\n#define NULL 0\n#define WCHAR_MIN (-2147483647-1)\n#define WCHAR_MAX 2147483647\n/* wcslen wcscmp wcscpy wcsncpy wcschr wcscat mbstowcs wcstombs */\n\n"
    },
    {
        "UCHAR.H",
        "/* MiniOS cc built-in <uchar.h> */\ntypedef unsigned char char8_t;\ntypedef unsigned short char16_t;\ntypedef unsigned int char32_t;\ntypedef struct { int __count; int __value; } mbstate_t;\n#ifndef __STDC_UTF_16__\n#define __STDC_UTF_16__ 1\n#endif\n#ifndef __STDC_UTF_32__\n#define __STDC_UTF_32__ 1\n#endif\n\n"
    },
    {
        "WCTYPE.H",
        "/* MiniOS cc built-in <wctype.h> */\ntypedef unsigned int wint_t;\ntypedef int wctype_t;\ntypedef int wctrans_t;\n#define WEOF 4294967295U\n/* iswdigit iswalpha iswspace towupper towlower */\n\n"
    },
    {
        "INTTYPES.H",
        "/* MiniOS cc built-in <inttypes.h> */\n#include <stdint.h>\ntypedef long long imaxdiv_t_dummy;\ntypedef struct { long long quot; long long rem; } imaxdiv_t;\n#define PRId8 \"d\"\n#define PRIi8 \"i\"\n#define PRIu8 \"u\"\n#define PRIx8 \"x\"\n#define PRIX8 \"X\"\n#define PRId16 \"d\"\n#define PRIu16 \"u\"\n#define PRIx16 \"x\"\n#define PRId32 \"d\"\n#define PRIi32 \"i\"\n#define PRIu32 \"u\"\n#define PRIx32 \"x\"\n#define PRIX32 \"X\"\n#define PRId64 \"lld\"\n#define PRIi64 \"lli\"\n#define PRIu64 \"llu\"\n#define PRIx64 \"llx\"\n#define PRIX64 \"llX\"\n#define PRIdPTR \"d\"\n#define PRIuPTR \"u\"\n#define PRIxPTR \"x\"\n#define PRIdMAX \"lld\"\n#define PRIuMAX \"llu\"\n#define PRIdLEAST32 \"d\"\n#define PRIuLEAST32 \"u\"\n#define SCNd32 \"d\"\n#define SCNu32 \"u\"\n#define SCNd64 \"lld\"\n#define SCNu64 \"llu\"\n#define imaxabs llabs\n#define strtoimax strtoll\n#define strtoumax strtoull\n\n"
    },
    {
        "STDCOUNTOF.H",
        "/* MiniOS cc built-in <stdcountof.h> */\n#ifndef __MINIOS_STDCOUNTOF_DEFINED\n#define __MINIOS_STDCOUNTOF_DEFINED\n#define countof(a) (sizeof(a) / sizeof(0[a]))\n#endif\n\n"
    },
    {
        "COMPLEX.H",
        "/* MiniOS cc built-in <complex.h> */\n#define complex _Complex\n#define imaginary _Imaginary\n#define I 0.0\n#define _Complex_I 0.0\n#define complex_t_dummy 1\n#define creal(x) (x)\n#define cimag(x) 0.0\n#define conj(x) (x)\n#define cabs(x) fabs(x)\n#define carg(x) 0.0\n#define cproj(x) (x)\n#define CMPLX(r, i) (r)\n#define CMPLXF(r, i) (r)\n#define CMPLXL(r, i) (r)\n\n"
    },
    {
        "TGMATH.H",
        "/* MiniOS cc built-in <tgmath.h> */\n#include <math.h>\n#include <complex.h>\n\n"
    },
    {
        "LOCALE.H",
        "/* MiniOS cc built-in <locale.h> */\nstruct lconv {\n  char *decimal_point; char *thousands_sep; char *grouping;\n  char *int_curr_symbol; char *currency_symbol;\n  char *mon_decimal_point; char *mon_thousands_sep; char *mon_grouping;\n  char *positive_sign; char *negative_sign;\n  char int_frac_digits; char frac_digits; char p_cs_precedes;\n  char p_sep_by_space; char n_cs_precedes; char n_sep_by_space;\n  char p_sign_posn; char n_sign_posn;\n};\n#define LC_ALL 6\n#define LC_COLLATE 3\n#define LC_CTYPE 0\n#define LC_MONETARY 4\n#define LC_NUMERIC 1\n#define LC_TIME 2\n\n"
    },
    {
        "SIGNAL.H",
        "/* MiniOS cc built-in <signal.h> */\ntypedef int sig_atomic_t;\ntypedef int sigset_t;\n#define SIG_DFL ((void (*)(int))0)\n#define SIG_IGN ((void (*)(int))1)\n#define SIG_ERR ((void (*)(int))-1)\n#define SIGINT 2\n#define SIGILL 4\n#define SIGABRT 6\n#define SIGFPE 8\n#define SIGSEGV 11\n#define SIGTERM 15\n#define SIG_ATOMIC_MIN (-2147483647-1)\n#define SIG_ATOMIC_MAX 2147483647\n\n"
    },
    {
        "SETJMP.H",
        "/* MiniOS cc built-in <setjmp.h> */\ntypedef int jmp_buf[16];\n#define setjmp(env) 0\n#define longjmp(env, val) ((void)0)\n\n"
    },
    {
        "FENV.H",
        "/* MiniOS cc built-in <fenv.h> */\ntypedef int fenv_t;\ntypedef int fexcept_t;\n#define FE_INVALID 1\n#define FE_DIVBYZERO 2\n#define FE_OVERFLOW 4\n#define FE_UNDERFLOW 8\n#define FE_INEXACT 16\n#define FE_ALL_EXCEPT 31\n#define FE_TONEAREST 0\n#define FE_DOWNWARD 1\n#define FE_UPWARD 2\n#define FE_TOWARDZERO 3\n#define FE_DFL_ENV ((const fenv_t *)-1)\n\n"
    },
    {
        "THREADS.H",
        "/* MiniOS cc built-in <threads.h> */\ntypedef unsigned int thrd_t;\ntypedef int once_flag;\ntypedef struct { int locked; } mtx_t;\ntypedef struct { int dummy; } cnd_t;\ntypedef struct { int dummy; } tss_t;\ntypedef void (*tss_dtor_t)(void *);\ntypedef int (*thrd_start_t)(void *);\n#define ONCE_FLAG_INIT 0\n#define mtx_plain 0\n#define mtx_recursive 1\n#define mtx_timed 2\n#define thrd_success 0\n#define thrd_busy 1\n#define thrd_error 2\n#define thrd_nomem 3\n#define thrd_timedout 4\n#define TSS_DTOR_ITERATIONS 4\n\n"
    },
    {
        "ISO646.H",
        "/* MiniOS cc built-in <iso646.h> */\n#define and &&\n#define and_eq &=\n#define bitand &\n#define bitor |\n#define compl ~\n#define not !\n#define not_eq !=\n#define or ||\n#define or_eq |=\n#define xor ^\n#define xor_eq ^=\n\n"
    },
};

static const char *cc_builtin_header(const char *name)
{
    unsigned int i;

    for (i = 0; i < sizeof(cc_builtin_headers) / sizeof(cc_builtin_headers[0]);
         i++) {
        const char *want = cc_builtin_headers[i].name;
        const char *got = name;

        while (*want != 0) {
            char a = *got++;
            char b = *want++;

            if (a >= 'a' && a <= 'z') {
                a = (char)(a - 32);
            }
            if (b >= 'a' && b <= 'z') {
                b = (char)(b - 32);
            }
            if (a != b) {
                break;
            }
        }
        if (*want == 0 && *got == 0) {
            return cc_builtin_headers[i].text;
        }
    }
    return 0;
}

static int cc_read_lib(const char *name, int depth)
{
    FatDirEntry entry;
    uint32_t index;
    uint32_t dir;
    uint32_t bytes = 0;
    const char *builtin;

    if (depth >= CC_PP_DEPTH) {
        cc_pp_error = 1;
        return -1;
    }
    dir = fat_current()->current_directory;
    if (fat_find_entry(dir, name, &entry, &index) != 0 ||
        (entry.attributes & FAT_ATTR_DIRECTORY)) {
        builtin = cc_builtin_header(name);
        if (builtin == 0) {
            cc_pp_error = 1;
            return -1;
        }
        {
            uint32_t save_line = cc_pp_line;
            int rc = cc_expand(builtin, (uint32_t)strlen(builtin), depth + 1);
            cc_pp_line = save_line;
            return rc;
        }
    }
    if (entry.file_size == 0 || entry.file_size > CC_LIB_SIZE) {
        cc_pp_error = 1;
        return -1;
    }
    if (fat_read_file(dir, name, cc_lib_src[depth], CC_LIB_SIZE, &bytes) != 0 ||
        bytes != entry.file_size) {
        cc_pp_error = 1;
        return -1;
    }
    {
        uint32_t save_line = cc_pp_line;
        int rc = cc_expand(cc_lib_src[depth], bytes, depth + 1);
        cc_pp_line = save_line;
        return rc;
    }
}

/* Parse a #define directive whose keyword ends at position k. */
static int pp_parse_define(const char *src, uint32_t line_end, uint32_t k)
{
    uint32_t name_start;
    uint32_t name_len;
    int is_func = 0;
    int variadic = 0;
    int np = 0;
    char pbuf[CC_MACRO_PARAM_BUF];
    int plen = 0;
    uint32_t body_start;
    uint32_t body_end;
    int slot;
    int i;

    while (k < line_end && (src[k] == ' ' || src[k] == '\t')) {
        k++;
    }
    name_start = k;
    while (k < line_end && pp_is_ident_char(src[k])) {
        k++;
    }
    name_len = k - name_start;
    if (name_len == 0 || name_len >= CC_MACRO_NAME) {
        cc_pp_error = 3;
        return -1;
    }
    if (k < line_end && src[k] == '(') {
        is_func = 1;
        k++;
        for (;;) {
            uint32_t ps;
            uint32_t pl;

            while (k < line_end && (src[k] == ' ' || src[k] == '\t')) {
                k++;
            }
            if (k >= line_end) {
                cc_pp_error = 3;
                return -1;
            }
            if (src[k] == ')') {
                k++;
                break;
            }
            ps = k;
            if (k + 2 < line_end && src[k] == '.' && src[k + 1] == '.' &&
                src[k + 2] == '.') {
                variadic = 1;
                k += 3;
                if (np >= CC_MACRO_PARAMS) {
                    cc_pp_error = 3;
                    return -1;
                }
                if (plen > 0) {
                    if (plen >= CC_MACRO_PARAM_BUF - 1) {
                        cc_pp_error = 3;
                        return -1;
                    }
                    pbuf[plen++] = ',';
                }
                if (plen + 11 >= CC_MACRO_PARAM_BUF) {
                    cc_pp_error = 3;
                    return -1;
                }
                memcpy(pbuf + plen, "__VA_ARGS__", 11);
                plen += 11;
                np++;
                while (k < line_end &&
                       (src[k] == ' ' || src[k] == '\t')) {
                    k++;
                }
                if (k < line_end && src[k] == ')') {
                    k++;
                    break;
                }
                cc_pp_error = 3;
                return -1;
            }
            while (k < line_end && pp_is_ident_char(src[k])) {
                k++;
            }
            pl = k - ps;
            if (pl == 0 || pl >= CC_NAME_LEN || np >= CC_MACRO_PARAMS) {
                cc_pp_error = 3;
                return -1;
            }
            if (plen + (int)pl + 2 >= CC_MACRO_PARAM_BUF) {
                cc_pp_error = 3;
                return -1;
            }
            if (plen > 0) {
                pbuf[plen++] = ',';
            }
            for (i = 0; i < (int)pl; i++) {
                pbuf[plen++] = src[ps + i];
            }
            np++;
            while (k < line_end && (src[k] == ' ' || src[k] == '\t')) {
                k++;
            }
            if (k < line_end && src[k] == ',') {
                k++;
                continue;
            }
            if (k < line_end && src[k] == ')') {
                k++;
                break;
            }
            cc_pp_error = 3;
            return -1;
        }
    } else {
        while (k < line_end && (src[k] == ' ' || src[k] == '\t')) {
            k++;
        }
    }
    body_start = k;
    body_end = line_end;
    while (body_end > body_start &&
           (src[body_end - 1] == ' ' || src[body_end - 1] == '\t' ||
            src[body_end - 1] == '\r')) {
        body_end--;
    }
    /* Strip comments from the replacement list (only trailing comments are
       handled inside directives; block comments spanning lines are rare). */
    for (i = (int)body_start; i < (int)body_end; ) {
        char ch = src[i];

        if (ch == '"' || ch == '\'') {
            char q = ch;

            i++;
            while (i < (int)body_end) {
                if (src[i] == '\\' && i + 1 < (int)body_end) {
                    i += 2;
                    continue;
                }
                if (src[i] == q) {
                    i++;
                    break;
                }
                i++;
            }
            continue;
        }
        if (ch == '/' && i + 1 < (int)body_end) {
            if (src[i + 1] == '/') {
                body_end = (uint32_t)i;
                break;
            }
            if (src[i + 1] == '*') {
                body_end = (uint32_t)i;
                break;
            }
        }
        i++;
    }
    while (body_end > body_start &&
           (src[body_end - 1] == ' ' || src[body_end - 1] == '\t' ||
            src[body_end - 1] == '\r')) {
        body_end--;
    }
    slot = macro_find(src + name_start, (int)name_len);
    if (slot < 0) {
        if (nmacros >= CC_MAX_MACROS) {
            cc_pp_error = 3;
            return -1;
        }
        slot = nmacros++;
    }
    for (i = 0; i < (int)name_len; i++) {
        macro_name[slot][i] = src[name_start + i];
    }
    macro_name[slot][name_len] = '\0';
    if (body_end - body_start >= CC_MACRO_BODY) {
        cc_pp_error = 3;
        return -1;
    }
    for (i = 0; i < (int)(body_end - body_start); i++) {
        macro_body[slot][i] = src[body_start + i];
    }
    macro_body[slot][body_end - body_start] = '\0';
    macro_func[slot] = (unsigned char)is_func;
    macro_nparams[slot] = (unsigned char)np;
    macro_variadic[slot] = (unsigned char)variadic;
    for (i = 0; i < plen; i++) {
        macro_params[slot][i] = pbuf[i];
    }
    macro_params[slot][plen] = '\0';
    return 0;
}

static int pp_eval_expanded(const char *src, uint32_t k, uint32_t line_end, int depth)
{
    uint32_t pos = k, plen = 0;
    char *prot = (char *)(cc_mem + (uint32_t)(depth + 6) * 65536u);
    int cond = 0;
    while (pos < line_end && plen < 4000) {
        if (pos + 7 <= line_end && strncmp(src + pos, "defined", 7) == 0 &&
            (pos == k || !pp_is_ident_char(src[pos-1])) &&
            (pos + 7 >= line_end || !pp_is_ident_char(src[pos+7]))) {
            uint32_t q = pos + 7;
            int paren = 0, found = 0;
            while (q < line_end && (src[q] == ' ' || src[q] == '\t')) q++;
            if (q < line_end && src[q] == '(') { paren = 1; q++; while (q < line_end && (src[q] == ' ' || src[q] == '\t')) q++; }
            {
                uint32_t ns = q;
                while (q < line_end && pp_is_ident_char(src[q])) q++;
                if (q > ns) found = macro_find(src + ns, (int)(q - ns)) >= 0;
            }
            if (paren) {
                while (q < line_end && src[q] != ')') q++;
                if (q < line_end) q++;
            }
            prot[plen++] = found ? '1' : '0';
            pos = q;
            continue;
        }
        prot[plen++] = src[pos++];
    }
    {
        uint32_t saved = cc_pp_len;
        if (cc_expand_text(prot, (int)plen, 0, 0) == 0) {
            uint32_t elen = cc_pp_len - saved;
            cond = pp_eval_if(cc_pp_out + saved, elen);
        }
        cc_pp_len = saved;
    }
    return cond;
}

static int cc_expand_raw(const char *src, uint32_t len, int depth)
{
    uint32_t i = 0;

    while (i < len) {
        uint32_t line_end = i;
        uint32_t next;
        uint32_t p = i;

        while (line_end < len && src[line_end] != '\n') {
            line_end++;
        }
        next = (line_end < len) ? line_end + 1 : line_end;
        if (line_end < len) cc_pp_line++;
        while (p < line_end && (src[p] == ' ' || src[p] == '\t')) {
            p++;
        }
        if (p < line_end && src[p] == '#') {
            uint32_t k = p + 1;
            uint32_t ks;
            uint32_t klen;

            while (k < line_end && (src[k] == ' ' || src[k] == '\t')) {
                k++;
            }
            ks = k;
            while (k < line_end && pp_is_ident_char(src[k])) {
                k++;
            }
            klen = k - ks;
            if (klen > 0 && pp_word_eq(src + ks, klen, "ifdef")) {
                uint32_t ns;
                uint32_t nl;
                uint32_t pos = k;

                pp_parse_ident(src, line_end, &pos, &ns, &nl);
                if (nl == 0) {
                    cc_pp_error = 3;
                    return -1;
                }
                pp_push_cond(pp_active(), macro_find(src + ns, (int)nl) >= 0);
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (klen > 0 && pp_word_eq(src + ks, klen, "ifndef")) {
                uint32_t ns;
                uint32_t nl;
                uint32_t pos = k;

                pp_parse_ident(src, line_end, &pos, &ns, &nl);
                if (nl == 0) {
                    cc_pp_error = 3;
                    return -1;
                }
                pp_push_cond(pp_active(), macro_find(src + ns, (int)nl) < 0);
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (klen > 0 && pp_word_eq(src + ks, klen, "if")) {
                int parent = pp_active();
                int cond = 0;

                if (parent) {
                    uint32_t pos = k;
                    uint32_t plen = 0;
                    char *prot = (char *)(cc_mem + (uint32_t)(depth + 5) * 65536u);
                    while (pos < line_end && plen < 4000) {
                        if (pos + 7 <= line_end && strncmp(src + pos, "defined", 7) == 0 &&
                            (pos == k || !pp_is_ident_char(src[pos-1])) &&
                            (pos + 7 >= line_end || !pp_is_ident_char(src[pos+7]))) {
                            uint32_t q = pos + 7;
                            int paren = 0, found = 0;
                            while (q < line_end && (src[q] == ' ' || src[q] == '\t')) q++;
                            if (q < line_end && src[q] == '(') { paren = 1; q++; while (q < line_end && (src[q] == ' ' || src[q] == '\t')) q++; }
                            {
                                uint32_t ns = q;
                                while (q < line_end && pp_is_ident_char(src[q])) q++;
                                if (q > ns) found = macro_find(src + ns, (int)(q - ns)) >= 0;
                            }
                            if (paren) {
                                while (q < line_end && src[q] != ')') q++;
                                if (q < line_end) q++;
                            }
                            prot[plen++] = found ? '1' : '0';
                            pos = q;
                            continue;
                        }
                        prot[plen++] = src[pos++];
                    }
                    {
                        uint32_t saved = cc_pp_len;
                        if (cc_expand_text(prot, (int)plen, 0, 0) == 0) {
                            uint32_t elen = cc_pp_len - saved;
                            cond = pp_eval_if(cc_pp_out + saved, elen);
                        } else {
                            cond = 0;
                        }
                        cc_pp_len = saved;
                    }
                    if (cc_pp_error != 0) {
                        return -1;
                    }
                }
                pp_push_cond(parent, cond);
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (klen > 0 && (pp_word_eq(src + ks, klen, "elifdef") ||
                             pp_word_eq(src + ks, klen, "elifndef"))) {
                uint32_t ns;
                uint32_t nl;
                uint32_t pos = k;
                int want_defined = pp_word_eq(src + ks, klen, "elifdef");
                int found;

                if (pp_ncond <= 0) {
                    cc_pp_error = 3;
                    return -1;
                }
                pp_parse_ident(src, line_end, &pos, &ns, &nl);
                if (nl == 0) {
                    cc_pp_error = 3;
                    return -1;
                }
                found = macro_find(src + ns, (int)nl) >= 0;
                {
                    int top = pp_ncond - 1;
                    int parent = (int)pp_cond[top].parent;

                    if (parent && !pp_cond[top].taken &&
                        (want_defined ? found : !found)) {
                        pp_cond[top].active = 1;
                        pp_cond[top].taken = 1;
                    } else {
                        pp_cond[top].active = 0;
                    }
                }
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (klen > 0 && pp_word_eq(src + ks, klen, "elif")) {
                if (pp_ncond <= 0) {
                    cc_pp_error = 3;
                    return -1;
                }
                {
                    int top = pp_ncond - 1;
                    int parent = (int)pp_cond[top].parent;

                    if (parent && !pp_cond[top].taken) {
                        int cond = pp_eval_expanded(src, k, line_end, depth);

                        pp_cond[top].active = (unsigned char)cond;
                        if (cond) {
                            pp_cond[top].taken = 1;
                        }
                    } else {
                        pp_cond[top].active = 0;
                    }
                }
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (klen > 0 && pp_word_eq(src + ks, klen, "else")) {
                if (pp_ncond <= 0) {
                    cc_pp_error = 3;
                    return -1;
                }
                {
                    int top = pp_ncond - 1;
                    int parent = (int)pp_cond[top].parent;

                    if (parent && !pp_cond[top].taken) {
                        pp_cond[top].active = 1;
                        pp_cond[top].taken = 1;
                    } else {
                        pp_cond[top].active = 0;
                    }
                }
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (klen > 0 && pp_word_eq(src + ks, klen, "endif")) {
                if (pp_ncond <= 0) {
                    cc_pp_error = 3;
                    return -1;
                }
                pp_ncond--;
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (klen > 0 && pp_word_eq(src + ks, klen, "include")) {
                if (pp_active()) {
                    uint32_t q = k;

                    while (q < line_end && (src[q] == ' ' || src[q] == '\t')) {
                        q++;
                    }
                    if (q < line_end && src[q] != '"' && src[q] != '<') {
                        uint32_t ms = q, ml = 0;
                        while (q < line_end && (pp_is_ident_char(src[q]))) q++;
                        ml = q - ms;
                        if (ml > 0) {
                            int mi = macro_find(src + ms, (int)ml);
                            if (mi >= 0 && !macro_func[mi]) {
                                const char *mb = macro_body[mi];
                                while (*mb == ' ' || *mb == '\t') mb++;
                                if (*mb == '"' || *mb == '<') {
                                    char close = (*mb == '"') ? '"' : '>';
                                    char nm2[16];
                                    int nl2 = 0;
                                    mb++;
                                    while (*mb && *mb != close && nl2 < 15) nm2[nl2++] = *mb++;
                                    nm2[nl2] = 0;
                                    if (nl2 > 0) {
                                        if (cc_read_lib(nm2, depth) != 0) return -1;
                                    }
                                }
                            }
                        }
                        if (line_end < len && pp_put('\n') != 0) return -1;
                        i = next;
                        continue;
                    }
                    if (q < line_end &&
                        (src[q] == '"' || src[q] == '<')) {
                        char close = (src[q] == '"') ? '"' : '>';
                        uint32_t ns = q + 1;
                        uint32_t nl;
                        char name[16];

                        q = ns;
                        while (q < line_end && src[q] != close) {
                            q++;
                        }
                        nl = q - ns;
                        if (nl == 0 || nl >= sizeof(name)) {
                            cc_pp_error = 1;
                            return -1;
                        }
                        memcpy(name, src + ns, nl);
                        name[nl] = '\0';
                        if (cc_read_lib(name, depth) != 0) {
                            return -1;
                        }
                    }
                }
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (klen > 0 && pp_word_eq(src + ks, klen, "define")) {
                if (pp_active()) {
                    if (pp_parse_define(src, line_end, k) != 0) {
                        return -1;
                    }
                }
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (klen > 0 && pp_word_eq(src + ks, klen, "undef")) {
                if (pp_active()) {
                    uint32_t ns;
                    uint32_t nl;
                    uint32_t pos = k;

                    pp_parse_ident(src, line_end, &pos, &ns, &nl);
                    if (nl == 0) {
                        cc_pp_error = 3;
                        return -1;
                    }
                    macro_undef(src + ns, (int)nl);
                }
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (klen > 0 && pp_word_eq(src + ks, klen, "embed")) {
                if (pp_active()) {
                    uint32_t q = k;
                    while (q < line_end && (src[q] == ' ' || src[q] == '\t')) q++;
                    if (q < line_end && (src[q] == '<' || src[q] == '"')) {
                        char close = (src[q] == '<') ? '>' : '"';
                        char name[32];
                        int nl = 0;
                        uint32_t fs = q + 1;
                        FatDirEntry ent;
                        uint32_t idx;
                        uint32_t bytes = 0;
                        q = fs;
                        while (q < line_end && src[q] != close && nl < 31) name[nl++] = src[q++];
                        name[nl] = 0;
                        if (nl > 0 && fat_find_entry(fat_current()->current_directory, name, &ent, &idx) == 0 &&
                            !(ent.attributes & FAT_ATTR_DIRECTORY) && ent.file_size > 0 &&
                            ent.file_size <= CC_LIB_SIZE &&
                            fat_read_file(fat_current()->current_directory, name, cc_lib_src[depth], CC_LIB_SIZE, &bytes) == 0) {
                            uint32_t z;
                            uint32_t lim = bytes;
                            if (lim > 2048) lim = 2048;
                            for (z = 0; z < lim; z++) {
                                char nb[8];
                                int nn = 0, v = (unsigned char)cc_lib_src[depth][z];
                                char rev[8];
                                int rn = 0;
                                if (v == 0) nb[nn++] = '0';
                                while (v > 0) { rev[rn++] = (char)('0' + v % 10); v /= 10; }
                                while (rn > 0) nb[nn++] = rev[--rn];
                                if (z > 0) { if (pp_put(',') != 0) return -1; }
                                for (rn = 0; rn < nn; rn++) if (pp_put(nb[rn]) != 0) return -1;
                            }
                        }
                    }
                }
                if (line_end < len && pp_put('\n') != 0) return -1;
                i = next;
                continue;
            }
            if (klen > 0 && pp_word_eq(src + ks, klen, "error")) {
                if (pp_active()) {
                    cc_pp_error = 3;
                    return -1;
                }
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (klen == 0 || pp_word_eq(src + ks, klen, "pragma") ||
                pp_word_eq(src + ks, klen, "line") ||
                pp_word_eq(src + ks, klen, "warning")) {
                if (line_end < len && pp_put('\n') != 0) {
                    return -1;
                }
                i = next;
                continue;
            }
            if (pp_active()) {
                cc_pp_error = 3;
                return -1;
            }
            if (line_end < len && pp_put('\n') != 0) {
                return -1;
            }
            i = next;
            continue;
        }
        if (!pp_active()) {
            if (line_end < len && pp_put('\n') != 0) {
                return -1;
            }
            i = next;
            continue;
        }
        {
            uint32_t ext = line_end;
            uint32_t scan = i;
            int pdepth = 0;
            int st = 0; /* 0 normal 1 string 2 char 3 line comment 4 block comment */
            while (scan < ext) {
                char ch = src[scan];
                if (st == 1 || st == 2) {
                    if (ch == '\\' && scan + 1 < ext) { scan += 2; continue; }
                    if ((st == 1 && ch == '"') || (st == 2 && ch == '\'')) st = 0;
                    scan++;
                    continue;
                }
                if (st == 3) {
                    if (ch == '\n') st = 0;
                    scan++;
                    continue;
                }
                if (st == 4) {
                    if (ch == '*' && scan + 1 < ext && src[scan+1] == '/') { st = 0; scan += 2; continue; }
                    scan++;
                    continue;
                }
                if (ch == '"') { st = 1; scan++; continue; }
                if (ch == '\'') { st = 2; scan++; continue; }
                if (ch == '/' && scan + 1 < ext && src[scan+1] == '/') { st = 3; scan += 2; continue; }
                if (ch == '/' && scan + 1 < ext && src[scan+1] == '*') { st = 4; scan += 2; continue; }
                if (ch == '(') pdepth++;
                else if (ch == ')' && pdepth > 0) pdepth--;
                scan++;
            }
            while (pdepth > 0 && ext < len && st == 0) {
                /* include the next physical line and update depth */
                if (src[ext] == '\n') ext++;
                while (ext < len) {
                    char ch = src[ext];
                    if (st == 1 || st == 2) {
                        if (ch == '\\' && ext + 1 < len) { ext += 2; continue; }
                        if ((st == 1 && ch == '"') || (st == 2 && ch == '\'')) st = 0;
                    } else if (st == 3) {
                        if (ch == '\n') st = 0;
                    } else if (st == 4) {
                        if (ch == '*' && ext + 1 < len && src[ext+1] == '/') { st = 0; ext += 2; continue; }
                    } else {
                        if (ch == '"') st = 1;
                        else if (ch == '\'') st = 2;
                        else if (ch == '/' && ext + 1 < len && src[ext+1] == '/') { st = 3; ext += 2; continue; }
                        else if (ch == '/' && ext + 1 < len && src[ext+1] == '*') { st = 4; ext += 2; continue; }
                        else if (ch == '(') pdepth++;
                        else if (ch == ')' && pdepth > 0) pdepth--;
                    }
                    if (ch == '\n') { ext++; break; }
                    ext++;
                }
            }
            if (cc_expand_text(src + i, (int)(ext - i), 0, 0) != 0) {
                return -1;
            }
            if (ext < len && pp_put('\n') != 0) {
                return -1;
            }
            i = (ext < len) ? ext + 1 : ext;
            continue;
        }
    }
    return 0;
}

static int cc_expand(const char *src, uint32_t len, int depth)
{
    char *buf;
    uint32_t i;
    uint32_t o = 0;
    int st = 0;

    if (depth >= CC_PP_DEPTH || len >= 65000u) {
        return cc_expand_raw(src, len, depth);
    }
    buf = (char *)(cc_mem + (uint32_t)depth * 65536u);
    i = 0;
    while (i < len) {
        char ch = src[i];
        if (ch == '\\' && i + 1 < len && src[i + 1] == '\n') {
            i += 2;
            continue;
        }
        if (ch == '\\' && i + 2 < len && src[i + 1] == '\r' && src[i + 2] == '\n') {
            i += 3;
            continue;
        }
        buf[o++] = ch;
        i++;
    }
    (void)st;
    return cc_expand_raw(buf, o, depth);
}

int cc_run_pp(const char *source, uint32_t length)
{
    pp_reset();
    pp_add_predefined();
    if (cc_expand(source, length, 0) == 0 && pp_ncond != 0) {
        cc_pp_error = 3;
    }
    if (cc_pp_error != 0) {
        if (cc_pp_error == 2) {
            vga_writeln("cc: expanded source too large.");
        } else if (cc_pp_error == 3) {
            vga_writeln("cc: preprocessor error (macro/#if syntax).");
        } else {
            vga_writeln("cc: cannot open included library.");
        }
        serial_write("cc: preprocess failed\n");
        return -4;
    }
    return cc_run(cc_pp_out, cc_pp_len);
}

/* Reset every per-program table and runtime state before parsing or loading
 * a snapshot.  Parsed tables are cleared here; the snapshot loader then
 * overwrites them with the saved contents. */
static void cc_reset_tables(void)
{
    int i;

    nnodes = 1; /* node 0 is the null sentinel */
    nstrings = 0;
    nfuncs = 0;
    nglobals = 0;
    depth = 0;
    cc_err = 0;
    cc_errmsg[0] = 0;
    flow = 0;
    goto_pending = 0;
    goto_target = 0;
    return_value = num_int(0);
    static_used = 16;
    stack_used = CC_STATIC_END;
    nstructs = 0;
    nenum_consts = 0;
    ntypedefs = 0;
    heap_init();
    parsing = 0;
    global_init_list = 0;
    ncall_names = 0;
    for (i = 0; i < CC_MAX_GLOBALS; i++) {
        global_names[i][0] = 0;
        global_type[i].kind = TK_INT;
        global_type[i].dims = 0;
        global_addr[i] = 0;
    }
    memset(funcs, 0, sizeof(funcs));
    /* Type and array metadata are per-program: clear them or a previous
       run's array slots leak into the next one. */
    memset(var_type, 0, sizeof(var_type));
    memset(node_type, 0, sizeof(node_type));
    memset(frame_func, 0, sizeof(frame_func));
    memset(str_lit_ptr, 0, sizeof(str_lit_ptr));
    /* Close any files left open by a previous run. */
    cc_files_close_all();
    memset(cc_files, 0, sizeof(cc_files));
}

/* Lex + parse a source buffer.  On success the parsed tables are ready for
 * cc_execute() or cc_serialize().  Syntax errors are printed here. */
static int cc_parse_source(const char *source, uint32_t length)
{
    cc_reset_tables();
    lex.src = source;
    lex.len = length;
    lex.pos = 0;
    lex.line = 1;
    lex.current.line = 1;

    lex_next(&lex);
    if (parse_program() != 0) {
        cc_text("cc: ");
        cc_text(cc_errmsg);
        cc_text(" (line ");
        out_num(cc_errline, 10, 0, ' ');
        cc_line(")");
        return -1;
    }
    return 0;
}

/* Run the parsed program: global initializers first, then main(). */
static int cc_execute(void)
{
    /* globals first, then main() */
    if (global_init_list != 0) {
        depth = 0;
        exec_block(global_init_list);
    }
    {
        int index = resolve_function("main");

        if (index < 0) {
            cc_line("cc: no main() found");
            cc_files_close_all();
            return -1;
        }
        depth = 0;
        {
            Num none[1];
            Num result;

            none[0] = num_int(0);
            result = call_function("main", 0, none);
            (void)result;
        }
        if (cc_err) {
            cc_text("cc: runtime error: ");
            cc_text(cc_errmsg);
            cc_text(" (line ");
            out_num(cc_errline, 10, 0, ' ');
            cc_line(")");
            cc_files_close_all();
            return -1;
        }
    }
    cc_files_close_all();
    cc_line("");
    return 0;
}

int cc_run(const char *source, uint32_t length)
{
    if (cc_parse_source(source, length) != 0) {
        return -1;
    }
    return cc_execute();
}

/* ---- MiniOS bytecode container ("MOSCCBIN") --------------------------- *
 *
 * This is NOT a native x86 executable and NOT a Windows .exe.  It is a
 * snapshot of the interpreter's parsed tables, loaded back by the same cc
 * interpreter inside MiniOS.  It lets a program run from a .bin file without
 * its .C source, and it can be copied to another MiniOS disk / USB stick.
 * ----------------------------------------------------------------------- */

#define CC_SNAP_MAGIC "MOSCCBIN"
#define CC_SNAP_VERSION 8

typedef struct {
    char magic[8];
    uint32_t version;
    uint32_t total_len;
    uint32_t reserved;
    uint32_t nnodes;
    uint32_t nfuncs;
    uint32_t nglobals;
    uint32_t nstrings;
    uint32_t nenum;
    uint32_t nstructs;
    uint32_t ntypedefs;
    uint32_t ncall;
    uint32_t global_init_list;
} CcBinHeader;

/* Bytes actually occupied by the parsed tables.  Only the used prefix of each
 * fixed-size table is stored, so raising a CC_MAX_* cap does not bloat the
 * image (or overflow the caller's buffer) when a program uses few entries.
 * Keep this formula in lock-step with cc_serialize()/cc_deserialize(). */
static int cc_snap_total(void)
{
    int nn = nnodes < 1 ? 1 : nnodes;
    int nf = nfuncs;
    int ng = nglobals;
    int ns = nstrings;
    int ne = nenum_consts;
    int nst = nstructs;
    int nt = ntypedefs;
    int nc = ncall_names;

    return (int)sizeof(CcBinHeader)
         + nn * (int)sizeof(Node)
         + nn * (int)sizeof(Type)
         + nn * 3 * (int)sizeof(int)
         + nn * (int)sizeof(double)
         + nn * (int)sizeof(int64_t)
         + nf * (int)sizeof(Function)
         + nf * CC_MAX_PARAMS * CC_NAME_LEN
         + nf * CC_MAX_VARS * CC_NAME_LEN
         + nf * CC_MAX_VARS * (int)sizeof(Type)
         + ng * CC_NAME_LEN
         + ng * (int)sizeof(Type)
         + ns * CC_STR_LEN
         + ne * (int)sizeof(EnumConst)
         + nst * (int)sizeof(StructDef)
         + nt * (int)sizeof(Typedef)
         + nc * CC_NAME_LEN;
}

static int cc_serialize(unsigned char *out, int cap, int *out_len)
{
    CcBinHeader h;
    int off = 0;
    int total = cc_snap_total();

    if (total > cap) {
        return -1;
    }
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, CC_SNAP_MAGIC, 8);
    h.version = CC_SNAP_VERSION;
    h.total_len = (uint32_t)total;
    h.nnodes = (uint32_t)nnodes;
    h.nfuncs = (uint32_t)nfuncs;
    h.nglobals = (uint32_t)nglobals;
    h.nstrings = (uint32_t)nstrings;
    h.nenum = (uint32_t)nenum_consts;
    h.nstructs = (uint32_t)nstructs;
    h.ntypedefs = (uint32_t)ntypedefs;
    h.ncall = (uint32_t)ncall_names;
    h.global_init_list = (uint32_t)global_init_list;

#define SNAP_W(ptr, len) do {                                              \
        if (off + (int)(len) > cap) {                                      \
            return -1;                                                    \
        }                                                                 \
        memcpy(out + off, (ptr), (len));                                  \
        off += (int)(len);                                                \
    } while (0)

    SNAP_W(&h, sizeof(h));
    SNAP_W(nodes, (int)h.nnodes * (int)sizeof(Node));
    SNAP_W(node_type, (int)h.nnodes * (int)sizeof(Type));
    SNAP_W(node_extra, (int)h.nnodes * 3 * (int)sizeof(int));
    SNAP_W(node_dbl, (int)h.nnodes * (int)sizeof(double));
    SNAP_W(node_i64, (int)h.nnodes * (int)sizeof(int64_t));
    SNAP_W(funcs, (int)h.nfuncs * (int)sizeof(Function));
    SNAP_W(param_names, (int)h.nfuncs * CC_MAX_PARAMS * CC_NAME_LEN);
    SNAP_W(var_names, (int)h.nfuncs * CC_MAX_VARS * CC_NAME_LEN);
    SNAP_W(var_type, (int)h.nfuncs * CC_MAX_VARS * (int)sizeof(Type));
    SNAP_W(global_names, (int)h.nglobals * CC_NAME_LEN);
    SNAP_W(global_type, (int)h.nglobals * (int)sizeof(Type));
    SNAP_W(strings, (int)h.nstrings * CC_STR_LEN);
    SNAP_W(enum_consts, (int)h.nenum * (int)sizeof(EnumConst));
    SNAP_W(structs, (int)h.nstructs * (int)sizeof(StructDef));
    SNAP_W(typedefs, (int)h.ntypedefs * (int)sizeof(Typedef));
    SNAP_W(call_name_table, (int)h.ncall * CC_NAME_LEN);
#undef SNAP_W

    if (off != total) {
        return -1;
    }
    *out_len = off;
    return 0;
}

static int cc_deserialize(const unsigned char *in, int len)
{
    CcBinHeader h;
    int off;

    if (len < (int)sizeof(h)) {
        return -1;
    }
    memcpy(&h, in, sizeof(h));
    if (memcmp(h.magic, CC_SNAP_MAGIC, 8) != 0) {
        return -1;
    }
    if (h.version != CC_SNAP_VERSION && h.version != 7) {
        return -1;
    }
    if (h.total_len != (uint32_t)len) {
        return -1;
    }

    cc_reset_tables();
    off = (int)sizeof(h);

/* NOTE: the macro parameter must NOT be named "len": that shadows the
 * function parameter len (total image bytes) and makes the bounds check
 * compare against the table size instead of the image size. */
#define SNAP_R(ptr, sz) do {                                               \
        if (off + (int)(sz) > len) {                                      \
            return -1;                                                     \
        }                                                                  \
        memcpy((ptr), in + off, (sz));                                     \
        off += (int)(sz);                                                  \
    } while (0)

    SNAP_R(nodes, (int)h.nnodes * (int)sizeof(Node));
    SNAP_R(node_type, (int)h.nnodes * (int)sizeof(Type));
    SNAP_R(node_extra, (int)h.nnodes * 3 * (int)sizeof(int));
    SNAP_R(node_dbl, (int)h.nnodes * (int)sizeof(double));
    SNAP_R(node_i64, (int)h.nnodes * (int)sizeof(int64_t));
    SNAP_R(funcs, (int)h.nfuncs * (int)sizeof(Function));
    SNAP_R(param_names, (int)h.nfuncs * CC_MAX_PARAMS * CC_NAME_LEN);
    SNAP_R(var_names, (int)h.nfuncs * CC_MAX_VARS * CC_NAME_LEN);
    SNAP_R(var_type, (int)h.nfuncs * CC_MAX_VARS * (int)sizeof(Type));
    SNAP_R(global_names, (int)h.nglobals * CC_NAME_LEN);
    SNAP_R(global_type, (int)h.nglobals * (int)sizeof(Type));
    SNAP_R(strings, (int)h.nstrings * CC_STR_LEN);
    SNAP_R(enum_consts, (int)h.nenum * (int)sizeof(EnumConst));
    SNAP_R(structs, (int)h.nstructs * (int)sizeof(StructDef));
    SNAP_R(typedefs, (int)h.ntypedefs * (int)sizeof(Typedef));
    SNAP_R(call_name_table, (int)h.ncall * CC_NAME_LEN);
#undef SNAP_R

    nnodes = (int)h.nnodes;
    nfuncs = (int)h.nfuncs;
    nglobals = (int)h.nglobals;
    nstrings = (int)h.nstrings;
    nenum_consts = (int)h.nenum;
    nstructs = (int)h.nstructs;
    ntypedefs = (int)h.ntypedefs;
    ncall_names = (int)h.ncall;
    global_init_list = (int)h.global_init_list;
    return 0;
}

/* Run a loaded MOSCCBIN image.  Returns 0 on success. */
int cc_run_snapshot(const unsigned char *ptr, uint32_t len)
{
    if (cc_deserialize(ptr, (int)len) != 0) {
        vga_writeln("cc: bad MiniOS bytecode bin (magic/version/size).");
        return -1;
    }
    return cc_execute();
}

/* Preprocess, parse and serialize a source file into a .bin image.  The
 * source is expanded first so #include and #define are baked into the image.
 * The serialized image is written into caller-provided out_buf (which may
 * alias source: expansion/parsing finish before serialization overwrites it). */
int cc_compile_source(const char *source, uint32_t length,
                      unsigned char *out_buf, int out_cap,
                      const char *out_path)
{
    int binlen = 0;
    int rc;

    if (out_buf == 0 || out_cap <= 0) {
        return -2;
    }
    pp_reset();
    pp_add_predefined();
    if (cc_expand(source, length, 0) == 0 && pp_ncond != 0) {
        cc_pp_error = 3;
    }
    if (cc_pp_error != 0) {
        if (cc_pp_error == 2) {
            vga_writeln("cc: expanded source too large.");
        } else if (cc_pp_error == 3) {
            vga_writeln("cc: preprocessor error (macro/#if syntax).");
        } else {
            vga_writeln("cc: cannot open included library.");
        }
        return -4;
    }
    if (cc_parse_source(cc_pp_out, cc_pp_len) != 0) {
        return -1;
    }
    if (cc_serialize(out_buf, out_cap, &binlen) != 0) {
        vga_writeln("cc: bytecode image too large.");
        return -2;
    }
    rc = fat_write_file(fat_current()->current_directory, out_path,
                        (const char *)out_buf, (uint32_t)binlen);
    if (rc != 0) {
        vga_writeln("cc: cannot write output .bin.");
        return -3;
    }
    cc_text("cc: compiled ");
    cc_text(out_path);
    cc_text(" (");
    {
        char numbuf[16];
        int n = 0;
        int v = binlen;

        if (v == 0) {
            numbuf[n++] = '0';
        }
        while (v > 0) {
            numbuf[n++] = (char)('0' + v % 10);
            v /= 10;
        }
        while (n > 0) {
            cc_char(numbuf[--n]);
        }
    }
    cc_line(" bytes).");
    return 0;
}
