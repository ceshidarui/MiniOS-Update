#include "editor.h"
#include "vga.h"
#include "keyboard.h"
#include "fat12.h"
#include "string.h"
#include "mouse.h"
#include "lang.h"
#include "ime.h"

#define EDITOR_MAX_LINES 100
#define EDITOR_MAX_COLS 79
#define EDITOR_MAX_BYTES 8192
#define EDITOR_TEXT_ROWS 23
#define EDITOR_TOP_ROW 1
#define EDITOR_BOTTOM_ROW 24

typedef struct {
    char lines[EDITOR_MAX_LINES][EDITOR_MAX_COLS + 1];
    int line_count;
    int cursor_line;
    int cursor_col;
    int top_line;
    int dirty;
    int quit_armed;
    char filename[128];
    const char *title_en;
    const char *title_zh;
    char message[80];
    char load_buffer[EDITOR_MAX_BYTES];
    char save_buffer[EDITOR_MAX_BYTES];
} Editor;

static Editor editor;

/* ---- UTF-8 helpers ------------------------------------------------
 * Lines hold UTF-8 bytes (Chinese committed by the pinyin IME is 3 bytes
 * and occupies 2 screen cells).  Editing operations must never cut a
 * multi-byte sequence in half, so Backspace/Delete/Left/Right step by
 * whole code points and the cursor position is converted to screen cells
 * for drawing and for mouse clicks. */
static int utf8_is_cont(char c)
{
    return (((unsigned char)c) & 0xC0u) == 0x80u;
}

/* Start index of the code point that ends just before pos. */
static int utf8_prev(const char *s, int pos)
{
    int i;

    if (pos <= 0) {
        return 0;
    }
    i = pos - 1;
    while (i > 0 && utf8_is_cont(s[i])) {
        i--;
    }
    return i;
}

/* Index of the next code point after the one starting at pos. */
static int utf8_step(const char *s, int pos)
{
    int n = (int)strlen(s);
    int i = pos + 1;

    while (i < n && utf8_is_cont(s[i])) {
        i++;
    }
    return i;
}

/* Screen cells used by the code point starting at pos: 2 for a hanzi
 * that the VGA renderer can draw, 1 for ASCII or anything else. */
static int utf8_cells(const char *s, int pos)
{
    unsigned char b = (unsigned char)s[pos];
    int need;
    uint32_t cp;
    int i = pos + 1;
    int k = 0;

    if (b < 0x80u) {
        return 1;
    }
    if ((b & 0xE0u) == 0xC0u) {
        need = 1;
        cp = b & 0x1Fu;
    } else if ((b & 0xF0u) == 0xE0u) {
        need = 2;
        cp = b & 0x0Fu;
    } else if ((b & 0xF8u) == 0xF0u) {
        need = 3;
        cp = b & 0x07u;
    } else {
        return 1;
    }
    while (k < need && s[i] != '\0' && utf8_is_cont(s[i])) {
        cp = (cp << 6) | (((unsigned char)s[i]) & 0x3Fu);
        i++;
        k++;
    }
    if (k == need) {
        int page;
        int slot;

        if (lang_hanzi_slot(cp, &page, &slot) == 0) {
            return 2;
        }
    }
    return 1;
}

/* Screen column where the cursor (a byte offset) should be drawn. */
static int editor_cursor_screen_col(void)
{
    const char *s = editor.lines[editor.cursor_line];
    int col = 0;
    int i = 0;

    while (s[i] != '\0' && i < editor.cursor_col) {
        col += utf8_cells(s, i);
        i = utf8_step(s, i);
    }
    return col;
}

/* Byte offset of the code point shown at screen column screen_col. */
static int editor_byte_from_screen_col(const char *s, int screen_col)
{
    int col = 0;
    int i = 0;

    while (s[i] != '\0') {
        int cells = utf8_cells(s, i);
        int next = utf8_step(s, i);

        if (screen_col < col + cells) {
            return i;
        }
        col += cells;
        i = next;
    }
    return i;
}

static void editor_set_message(const char *message)
{
    strncpy(editor.message, message, sizeof(editor.message) - 1);
    editor.message[sizeof(editor.message) - 1] = '\0';
}

static void editor_clamp_cursor(void)
{
    if (editor.cursor_line < 0) {
        editor.cursor_line = 0;
    }
    if (editor.cursor_line >= editor.line_count) {
        editor.cursor_line = editor.line_count - 1;
    }
    if (editor.cursor_col < 0) {
        editor.cursor_col = 0;
    }

    int line_length = (int)strlen(editor.lines[editor.cursor_line]);
    if (editor.cursor_col > line_length) {
        editor.cursor_col = line_length;
    }
    /* Never leave the cursor in the middle of a multi-byte character. */
    while (editor.cursor_col > 0 &&
           utf8_is_cont(editor.lines[editor.cursor_line][editor.cursor_col])) {
        editor.cursor_col--;
    }
}

static void editor_ensure_visible(void)
{
    if (editor.cursor_line < editor.top_line) {
        editor.top_line = editor.cursor_line;
    }
    if (editor.cursor_line >= editor.top_line + EDITOR_TEXT_ROWS) {
        editor.top_line = editor.cursor_line - EDITOR_TEXT_ROWS + 1;
    }
    if (editor.top_line < 0) {
        editor.top_line = 0;
    }
    if (editor.top_line > editor.line_count - 1) {
        editor.top_line = editor.line_count - 1;
    }
}

static void editor_render(void)
{
    char title[64];

    /* The full redraw below overwrites the software pointer. Restore the
       cell it covered and redraw the pointer after the screen is rebuilt. */
    mouse_erase();

    vga_fill_rect(0, 0, 1, VGA_WIDTH, ' ', 0x1F);
    if (editor.title_en != 0) {
        strcpy(title, tr(editor.title_en, editor.title_zh));
    } else {
        strcpy(title, tr("EDIT ", "编辑 "));
    }
    strncat(title, editor.filename[0] != '\0' ? editor.filename : "<new>",
            sizeof(title) - strlen(title) - 1);
    vga_draw_string(0, 0, title, 0x1F);
    vga_draw_string(0, 56, tr("Ctrl+S Save", "Ctrl+S 保存"), 0x1F);
    vga_draw_string(0, 69, tr("Ctrl+Q Quit", "Ctrl+Q 退出"), 0x1F);

    for (int row = 0; row < EDITOR_TEXT_ROWS; row++) {
        int screen_row = EDITOR_TOP_ROW + row;
        int line_index = editor.top_line + row;

        vga_fill_rect(screen_row, 0, 1, VGA_WIDTH, ' ', 0x07);
        if (line_index < editor.line_count) {
            vga_draw_string(screen_row, 0, editor.lines[line_index], 0x07);
        }
    }

    vga_fill_rect(EDITOR_BOTTOM_ROW, 0, 1, VGA_WIDTH, ' ', 0x70);
    vga_draw_string(EDITOR_BOTTOM_ROW, 0, editor.message, 0x70);

    editor_ensure_visible();
    vga_set_cursor(EDITOR_TOP_ROW + (editor.cursor_line - editor.top_line),
                   editor_cursor_screen_col());
    mouse_render();
}

/* Map a mouse click on a text-cell to a document cursor position. */
static void editor_mouse_click(int screen_row, int screen_col)
{
    int line_index;

    /* Only the text area responds: rows EDITOR_TOP_ROW .. BOTTOM_ROW-1. */
    if (screen_row < EDITOR_TOP_ROW ||
        screen_row > EDITOR_BOTTOM_ROW - 1) {
        return;
    }

    line_index = editor.top_line + (screen_row - EDITOR_TOP_ROW);
    if (line_index < 0 || line_index >= editor.line_count) {
        return;
    }

    /* Convert the screen cell to a byte offset, stepping over whole UTF-8
       code points (a hanzi occupies 2 cells but 3 bytes). */
    editor.cursor_line = line_index;
    editor.cursor_col =
        editor_byte_from_screen_col(editor.lines[line_index], screen_col);
}

static void editor_load(const char *filename)
{
    uint32_t bytes_read = 0;
    int line = 0;
    int col = 0;
    int read_result;

    memset(&editor, 0, sizeof(editor));
    strncpy(editor.filename, filename, sizeof(editor.filename) - 1);
    editor.line_count = 1;
    editor.lines[0][0] = '\0';

    read_result = fat_read_file(fat_current()->current_directory, filename,
                                editor.load_buffer, sizeof(editor.load_buffer),
                                &bytes_read);
    if (read_result != 0) {
        editor_set_message(tr("New file. Ctrl+S saves to current directory.",
                              "新文件。按 Ctrl+S 保存到当前目录。"));
        return;
    }

    for (uint32_t i = 0; i < bytes_read; i++) {
        char c = editor.load_buffer[i];

        if (c == '\r') {
            continue;
        }

        if (c == '\n') {
            editor.lines[line][col] = '\0';
            line++;
            col = 0;
            if (line >= EDITOR_MAX_LINES) {
                editor.line_count = EDITOR_MAX_LINES;
                editor_set_message(tr("File too large: line limit reached.",
                                      "文件过大：已达行数上限。"));
                return;
            }
        } else if (col < EDITOR_MAX_COLS) {
            editor.lines[line][col++] = c;
        }
    }

    editor.lines[line][col] = '\0';
    if (bytes_read > 0 && editor.load_buffer[bytes_read - 1] == '\n' &&
        col == 0) {
        editor.line_count = line;
    } else {
        editor.line_count = line + 1;
    }

    if (editor.line_count <= 0) {
        editor.line_count = 1;
    }
    editor_set_message(tr("Ctrl+S save, Ctrl+Q quit.",
                          "Ctrl+S 保存，Ctrl+Q 退出。"));
}

static int editor_save(void)
{
    uint32_t total = 0;

    for (int i = 0; i < editor.line_count; i++) {
        int length = (int)strlen(editor.lines[i]);
        if (total + (uint32_t)length + 1u > sizeof(editor.save_buffer)) {
            editor_set_message(tr("Save failed: file exceeds 8192 bytes.",
                                   "保存失败：文件超过 8192 字节。"));
            return -1;
        }
        memcpy(editor.save_buffer + total, editor.lines[i], (size_t)length);
        total += (uint32_t)length;
        editor.save_buffer[total++] = '\n';
    }

    if (fat_write_file(fat_current()->current_directory, editor.filename,
                       editor.save_buffer, total) != 0) {
        editor_set_message(tr("Save failed: check name or disk space.",
                              "保存失败：检查文件名或磁盘空间。"));
        return -1;
    }

    editor.dirty = 0;
    editor.quit_armed = 0;
    editor_set_message(tr("Saved file.", "文件已保存。"));
    return 0;
}

static void editor_insert_bytes(const char *s, int len)
{
    int line_length = (int)strlen(editor.lines[editor.cursor_line]);
    int i;

    if (len <= 0) {
        return;
    }
    if (line_length + len >= EDITOR_MAX_COLS) {
        editor_set_message(tr("Line is full.", "该行已满。"));
        return;
    }

    if (editor.cursor_col > line_length) {
        editor.cursor_col = line_length;
    }

    for (i = line_length; i >= editor.cursor_col; i--) {
        editor.lines[editor.cursor_line][i + len] =
            editor.lines[editor.cursor_line][i];
    }
    for (i = 0; i < len; i++) {
        editor.lines[editor.cursor_line][editor.cursor_col + i] = s[i];
    }
    editor.cursor_col += len;
    editor.dirty = 1;
}

static void editor_insert_char(char c)
{
    editor_insert_bytes(&c, 1);
}

static void editor_backspace(void)
{
    int line_length;

    if (editor.cursor_col > 0) {
        int start = utf8_prev(editor.lines[editor.cursor_line],
                              editor.cursor_col);
        line_length = (int)strlen(editor.lines[editor.cursor_line]);
        for (int i = editor.cursor_col; i <= line_length; i++) {
            editor.lines[editor.cursor_line][start + (i - editor.cursor_col)] =
                editor.lines[editor.cursor_line][i];
        }
        editor.cursor_col = start;
        editor.dirty = 1;
        return;
    }

    if (editor.cursor_line > 0) {
        int previous_length =
            (int)strlen(editor.lines[editor.cursor_line - 1]);
        int current_length =
            (int)strlen(editor.lines[editor.cursor_line]);

        if (previous_length + current_length > EDITOR_MAX_COLS) {
            editor_set_message(tr("Cannot join: resulting line is too long.",
                                  "无法合并：合并后行太长。"));
            return;
        }

        strcat(editor.lines[editor.cursor_line - 1],
               editor.lines[editor.cursor_line]);

        for (int i = editor.cursor_line; i < editor.line_count - 1; i++) {
            strcpy(editor.lines[i], editor.lines[i + 1]);
        }

        editor.line_count--;
        editor.cursor_line--;
        editor.cursor_col = previous_length;
        editor.dirty = 1;
    }
}

static void editor_delete(void)
{
    int line_length = (int)strlen(editor.lines[editor.cursor_line]);

    if (editor.cursor_col < line_length) {
        int end = utf8_step(editor.lines[editor.cursor_line],
                            editor.cursor_col);

        for (int i = editor.cursor_col; i <= line_length - (end - editor.cursor_col); i++) {
            editor.lines[editor.cursor_line][i] =
                editor.lines[editor.cursor_line][i + (end - editor.cursor_col)];
        }
        editor.dirty = 1;
        return;
    }

    if (editor.cursor_line + 1 < editor.line_count) {
        int current_length = line_length;
        int next_length =
            (int)strlen(editor.lines[editor.cursor_line + 1]);

        if (current_length + next_length > EDITOR_MAX_COLS) {
            editor_set_message(tr("Cannot join: resulting line is too long.",
                                  "无法合并：合并后行太长。"));
            return;
        }

        strcat(editor.lines[editor.cursor_line],
               editor.lines[editor.cursor_line + 1]);

        for (int i = editor.cursor_line + 1; i < editor.line_count - 1; i++) {
            strcpy(editor.lines[i], editor.lines[i + 1]);
        }

        editor.line_count--;
        editor.dirty = 1;
    }
}

static void editor_enter(void)
{
    char suffix[EDITOR_MAX_COLS + 1];

    if (editor.line_count >= EDITOR_MAX_LINES) {
        editor_set_message(tr("Too many lines.", "行数太多。"));
        return;
    }

    strcpy(suffix, editor.lines[editor.cursor_line] + editor.cursor_col);
    editor.lines[editor.cursor_line][editor.cursor_col] = '\0';

    for (int i = editor.line_count; i > editor.cursor_line + 1; i--) {
        strcpy(editor.lines[i], editor.lines[i - 1]);
    }
    strcpy(editor.lines[editor.cursor_line + 1], suffix);

    editor.line_count++;
    editor.cursor_line++;
    editor.cursor_col = 0;
    editor.dirty = 1;
}

/* Build an 8.3-safe name: take the base name (after any path), drop an
   existing extension, cap the base at 8 characters, and append ext. */
static void editor_normalize_name(const char *input, const char *ext,
                                  char *out, int out_size)
{
    const char *start = input;
    const char *p = input;
    char base[9];
    int n = 0;

    while (*p != '\0') {
        if (*p == '\\' || *p == '/' || *p == ':') {
            start = p + 1;
        }
        p++;
    }
    p = start;
    while (*p != '\0' && *p != '.' && n < 8) {
        base[n++] = *p++;
    }
    if (n == 0) {
        strcpy(base, "NEW");
        n = 3;
    }
    base[n] = '\0';
    strncpy(out, base, (size_t)out_size - 1);
    out[out_size - 1] = '\0';
    if (ext != 0) {
        strncat(out, ext, (size_t)out_size - strlen(out) - 1);
    }
}

void editor_run_ext(const char *filename, const char *ext,
                    const char *title_en, const char *title_zh)
{
    char final_name[128];

    if (filename == 0 || filename[0] == '\0') {
        vga_writeln("Usage: edit <filename>");
        return;
    }
    if (ext != 0) {
        editor_normalize_name(filename, ext, final_name, sizeof(final_name));
    } else {
        strncpy(final_name, filename, sizeof(final_name) - 1);
        final_name[sizeof(final_name) - 1] = '\0';
    }
    editor_load(final_name);
    editor.title_en = title_en;
    editor.title_zh = title_zh;
    vga_clear();
    mouse_enable_pointer();
    editor_render();

    for (;;) {
        int c = keyboard_getchar();

        if (c != KEY_CTRL_Q && c != KEY_ESC) {
            editor.quit_armed = 0;
        }

        if (c == KEY_CTRL_SPACE) {
            int on = ime_toggle();

            editor_set_message(on
                ? tr("Pinyin IME on (Ctrl+Space to toggle).",
                     "拼音输入法已开启（Ctrl+Space 切换）。")
                : tr("Pinyin IME off.", "拼音输入法已关闭。"));
            editor_render();
            if (on) {
                ime_render_bar(EDITOR_BOTTOM_ROW);
            }
            continue;
        }

        if (ime_active()) {
            char commit[24];
            int consumed = ime_feed(c, commit, sizeof(commit));

            if (consumed) {
                int commit_len = 0;
                int passthrough;

                while (commit[commit_len] != '\0') {
                    commit_len++;
                }
                if (commit_len > 0) {
                    editor_insert_bytes(commit, commit_len);
                }
                passthrough = ime_take_passthrough();
                if (passthrough >= 0) {
                    char ch = (char)passthrough;

                    editor_insert_bytes(&ch, 1);
                }
                editor_clamp_cursor();
                editor_render();
                ime_render_bar(EDITOR_BOTTOM_ROW);
                continue;
            }
            /* Not consumed by the IME: fall through to normal editing. */
        }

        if (c == KEY_CTRL_S) {
            editor_save();
        } else if (c == KEY_CTRL_Q || c == KEY_ESC) {
            if (editor.dirty && !editor.quit_armed) {
                editor.quit_armed = 1;
                editor_set_message(tr("Unsaved changes: press Ctrl+Q again to quit.",
                                      "有未保存的修改：再按一次 Ctrl+Q 退出。"));
            } else {
                break;
            }
        } else if (c == '\n') {
            editor_enter();
        } else if (c == '\b') {
            editor_backspace();
        } else if (c == KEY_DELETE) {
            editor_delete();
        } else if (c == KEY_UP) {
            if (editor.cursor_line > 0) {
                editor.cursor_line--;
            }
        } else if (c == KEY_DOWN) {
            if (editor.cursor_line + 1 < editor.line_count) {
                editor.cursor_line++;
            }
        } else if (c == KEY_LEFT) {
            if (editor.cursor_col > 0) {
                editor.cursor_col = utf8_prev(
                    editor.lines[editor.cursor_line], editor.cursor_col);
            } else if (editor.cursor_line > 0) {
                editor.cursor_line--;
                editor.cursor_col =
                    (int)strlen(editor.lines[editor.cursor_line]);
            }
        } else if (c == KEY_RIGHT) {
            int line_length =
                (int)strlen(editor.lines[editor.cursor_line]);
            if (editor.cursor_col < line_length) {
                editor.cursor_col = utf8_step(
                    editor.lines[editor.cursor_line], editor.cursor_col);
            } else if (editor.cursor_line + 1 < editor.line_count) {
                editor.cursor_line++;
                editor.cursor_col = 0;
            }
        } else if (c == KEY_HOME) {
            editor.cursor_col = 0;
        } else if (c == KEY_END) {
            editor.cursor_col =
                (int)strlen(editor.lines[editor.cursor_line]);
        } else if (c == KEY_PAGE_UP) {
            editor.cursor_line -= EDITOR_TEXT_ROWS;
            if (editor.cursor_line < 0) {
                editor.cursor_line = 0;
            }
        } else if (c == KEY_PAGE_DOWN) {
            editor.cursor_line += EDITOR_TEXT_ROWS;
            if (editor.cursor_line >= editor.line_count) {
                editor.cursor_line = editor.line_count - 1;
            }
        } else if (c == KEY_MOUSE_CLICK) {
            int click_row;
            int click_col;
            if (mouse_consume_click(&click_row, &click_col)) {
                editor_mouse_click(click_row, click_col);
            }
        } else if (c == KEY_MOUSE_RCLICK) {
            int click_row;
            int click_col;
            mouse_consume_right_click(&click_row, &click_col);
            continue;
        } else if (c >= 32 && c < 127) {
            editor_insert_char((char)c);
        } else {
            continue;
        }

        editor_clamp_cursor();
        editor_render();
    }

    mouse_disable_pointer();
    vga_clear();
}

void editor_run(const char *filename)
{
    editor_run_ext(filename, 0, 0, 0);
}
