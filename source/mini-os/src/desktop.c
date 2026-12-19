#include "desktop.h"
#include "vga.h"
#include "keyboard.h"
#include "mouse.h"
#include "string.h"
#include "lang.h"
#include "fat12.h"
#include "shell.h"
#include "editor.h"
#include "system.h"
#include "update.h"
#include "app.h"
#include "chat.h"
#include "diskmgr.h"

/* Color attributes chosen without relying on bit 3 (in Chinese mode bit 3
   selects the VGA font page instead of bright foreground). */
#define COL_BG      0x17u   /* blue background, light gray text */
#define COL_BAR     0x70u   /* inverse white bar */
#define COL_TEXT    0x07u   /* gray on black */
#define COL_SEL     0x70u
#define COL_DESK    0x30u   /* classic Win98 teal desktop */
#define COL_DESK_TX 0x37u   /* light text on teal */
#define COL_WIN     0x70u   /* light gray Win98 menu/window face */
#define COL_WIN_SEL 0x17u   /* navy selection bar */

#define DESK_MAX_TOTAL   64
#define DESK_VISIBLE     14

typedef struct {
    int id;
    int row;
    int col;
    int width;
    int height;
    const char *art;
    const char *label_en;
    const char *label_zh;
    uint8_t color;
} DesktopIcon;

enum {
    ICON_SHELL = 1,
    ICON_FILES,
    ICON_NOTEPAD,
    ICON_ABOUT,
    ICON_LANG,
    ICON_POWER,
    ICON_REBOOT,
    ICON_HELP,
    ICON_C,
    ICON_PY,
    ICON_EDITOR,
    ICON_HELLO,
    ICON_INFO,
    ICON_GFX,
    ICON_SOUND,
    ICON_CONV,
    ICON_CHAT,
    ICON_DISK,
    ICON_UPD_AUTO,
    ICON_UPD_NOW
};

/* Win98-style desktop: icons are arranged in vertical columns (5 per
   column, 6 columns), with a standalone Start button at the bottom left
   and no taskbar strip. */
#define ICON_CELL_W 10
#define ICON_CELL_H 3
#define ICON_ROWS    7

static const DesktopIcon desktop_icons[] = {
    { ICON_SHELL,   0,  0, 4, 2, "SH", "Shell",       "Shell",      0x27u },
    { ICON_FILES,   3,  0, 4, 2, "DR", "Files",       "我的文件",   0x47u },
    { ICON_NOTEPAD, 6,  0, 4, 2, "TX", "Notepad",     "记事本",     0x37u },
    { ICON_ABOUT,   9,  0, 4, 2, "i",  "About",       "关于",       0x57u },
    { ICON_LANG,   12,  0, 4, 2, "文", "Language",    "语言",       0x67u },

    { ICON_POWER,   0, 10, 4, 2, "OF", "Power",       "关机",       0x47u },
    { ICON_REBOOT,  3, 10, 4, 2, "RS", "Reboot",      "重启",       0x27u },
    { ICON_HELP,    6, 10, 4, 2, "?",  "Help",        "帮助",       0x57u },
    { ICON_C,       9, 10, 4, 2, "C",  "C Editor",    "C 编辑器",   0x47u },
    { ICON_PY,     12, 10, 4, 2, "PY", "Py Editor",   "Py 编辑器",  0x27u },

    { ICON_EDITOR,  0, 20, 4, 2, "ED", "Text Edit",   "文本编辑器", 0x37u },
    { ICON_HELLO,   3, 20, 4, 2, "HI", "HELLO.BIN",   "HELLO.BIN",  0x57u },
    { ICON_INFO,    6, 20, 4, 2, "IN", "INFO.BIN",    "INFO.BIN",   0x47u },
    { ICON_GFX,     9, 20, 4, 2, "GF", "GFX.BIN",     "GFX.BIN",    0x27u },
    { ICON_SOUND,  12, 20, 4, 2, "SN", "SOUND.BIN",   "SOUND.BIN",  0x37u },

    { ICON_CONV,    0, 30, 4, 2, "CV", "CONV.BIN",    "CONV.BIN",   0x57u },
    { ICON_CHAT,    6, 20, 4, 2, "CH", "Chat",        "聊天",       0x27u },
    { ICON_DISK,   12, 30, 4, 2, "DK", "Disk",        "磁盘管理",   0x57u },
};

typedef struct {
    char name[13];
    uint8_t attr;
    uint32_t size;
} DesktopEntry;

static DesktopEntry desk_all[DESK_MAX_TOTAL];
static int desk_all_count;
static DesktopEntry desk_entries[DESK_VISIBLE];
static int desk_count;

static int icon_count(void)
{
    return (int)(sizeof(desktop_icons) / sizeof(desktop_icons[0]));
}

static void draw_text_center(int row, const char *text, uint8_t color)
{
    int cells = 0;
    const unsigned char *p = (const unsigned char *)text;

    while (*p != '\0') {
        if (*p < 0x80u) {
            cells += 1;
            p++;
        } else {
            cells += 2;
            if (*p >= 0xF0u) {
                p += 4;
            } else if (*p >= 0xE0u) {
                p += 3;
            } else if (*p >= 0xC0u) {
                p += 2;
            } else {
                p++;
            }
        }
    }
    if (cells > VGA_WIDTH) {
        cells = VGA_WIDTH;
    }
    vga_draw_string(row, (VGA_WIDTH - cells) / 2, text, color);
}

static void format_83_name(const FatDirEntry *entry, char *out)
{
    int i, len = 0;

    for (i = 8 - 1; i >= 0 && entry->name[i] == ' '; i--) { }
    for (int j = 0; j <= i; j++) {
        out[len++] = entry->name[j];
    }
    if (entry->extension[0] != ' ') {
        out[len++] = '.';
        for (i = 3 - 1; i >= 0 && entry->extension[i] == ' '; i--) { }
        for (int j = 0; j <= i; j++) {
            out[len++] = entry->extension[j];
        }
    }
    out[len] = '\0';
}

static char ascii_lower(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static int ext_is(const char *name, const char *ext)
{
    int nl = (int)strlen(name);
    int el = (int)strlen(ext);

    if (nl < el) {
        return 0;
    }
    for (int i = 0; i < el; i++) {
        if (ascii_lower(name[nl - el + i]) != ascii_lower(ext[i])) {
            return 0;
        }
    }
    return 1;
}

static int desk_all_collect(const FatDirEntry *entry, uint32_t index, void *context)
{
    uint8_t first = (uint8_t)entry->name[0];

    (void)index;
    (void)context;

    if (first == 0x00 || first == 0xE5 || first == '.') {
        return 0;
    }
    if (entry->attributes & FAT_ATTR_VOLUME_ID) {
        return 0;
    }
    if (desk_all_count >= DESK_MAX_TOTAL) {
        return 1;
    }
    memset(&desk_all[desk_all_count], 0, sizeof(desk_all[0]));
    format_83_name(entry, desk_all[desk_all_count].name);
    desk_all[desk_all_count].attr = entry->attributes;
    desk_all[desk_all_count].size = entry->file_size;
    desk_all_count++;
    return 0;
}

/* Find C:\DESKTOP.  With create=0 this never writes to the disk, so it is
   safe to call from desktop_draw(). */
static int desktop_find_desktop(uint32_t *cluster, int create)
{
    FatDirEntry entry;
    uint32_t index;
    int rc;

    if (fat_select(0) != 0) {
        return -1;
    }
    if (fat_find_entry(0, "DESKTOP", &entry, &index) == 0 &&
        (entry.attributes & FAT_ATTR_DIRECTORY) && entry.cluster_low != 0) {
        if (cluster != 0) {
            *cluster = entry.cluster_low;
        }
        return 0;
    }
    if (!create) {
        return -1;
    }
    rc = fat_make_directory(0, "DESKTOP");
    if (rc != 0 && rc != -2) {
        return -1;
    }
    if (fat_find_entry(0, "DESKTOP", &entry, &index) != 0 ||
        (entry.attributes & FAT_ATTR_DIRECTORY) == 0 ||
        entry.cluster_low == 0) {
        return -1;
    }
    if (cluster != 0) {
        *cluster = entry.cluster_low;
    }
    return 0;
}

static int desktop_enter_root(void)
{
    if (fat_select(0) != 0) {
        return -1;
    }
    return fat_change_directory("/");
}

static int desktop_enter_desktop(uint32_t *cluster)
{
    uint32_t dir;
    FatDrive *drive;

    if (desktop_find_desktop(&dir, 1) != 0) {
        return -1;
    }
    drive = fat_current();
    if (drive == 0 || !drive->valid) {
        return -1;
    }
    drive->current_directory = dir;
    strcpy(drive->current_path, "/DESKTOP/");
    if (cluster != 0) {
        *cluster = dir;
    }
    return 0;
}

static int desktop_file_exists(uint32_t dir, const char *name)
{
    FatDirEntry entry;
    uint32_t index;

    if (fat_find_entry(dir, name, &entry, &index) != 0) {
        return 0;
    }
    return (entry.attributes & FAT_ATTR_DIRECTORY) == 0;
}

static void desktop_refresh_desktop_files(void)
{
    uint32_t dir;
    int start, i;

    desk_all_count = 0;
    desk_count = 0;
    if (desktop_find_desktop(&dir, 0) != 0) {
        return;
    }
    if (fat_select(0) != 0) {
        return;
    }
    fat_dir_foreach(dir, desk_all_collect, 0);
    start = desk_all_count > DESK_VISIBLE ? desk_all_count - DESK_VISIBLE : 0;
    desk_count = desk_all_count - start;
    for (i = 0; i < desk_count; i++) {
        desk_entries[i] = desk_all[start + i];
    }
}

static const char *desktop_entry_tag(const DesktopEntry *entry)
{
    if (entry->attr & FAT_ATTR_DIRECTORY) {
        return "[DIR]";
    }
    if (ext_is(entry->name, ".PY")) {
        return "[PY ]";
    }
    if (ext_is(entry->name, ".C")) {
        return "[C  ]";
    }
    if (ext_is(entry->name, ".BIN")) {
        return "[BIN]";
    }
    if (ext_is(entry->name, ".TXT")) {
        return "[TXT]";
    }
    return "[FIL]";
}

static int text_cells(const char *text)
{
    int cells = 0;
    const unsigned char *p = (const unsigned char *)text;

    while (*p != '\0') {
        if (*p < 0x80u) {
            cells += 1;
            p++;
        } else {
            cells += 2;
            if (*p >= 0xF0u) {
                p += 4;
            } else if (*p >= 0xE0u) {
                p += 3;
            } else if (*p >= 0xC0u) {
                p += 2;
            } else {
                p++;
            }
        }
    }
    return cells;
}

static void draw_text_center_at(int row, int col, int width,
                                const char *text, uint8_t color)
{
    int cells = text_cells(text);
    if (cells > width) {
        cells = width;
    }
    vga_draw_string(row, col + (width - cells) / 2, text, color);
}

static void desktop_icon_slot(int slot, int *row, int *col)
{
    *col = (slot / ICON_ROWS) * ICON_CELL_W;
    *row = (slot % ICON_ROWS) * ICON_CELL_H;
}

/* Short 2-character tag for the small 4x2 desktop icon tile. */
static const char *desktop_entry_short_tag(const DesktopEntry *entry)
{
    if (entry->attr & FAT_ATTR_DIRECTORY) {
        return "DR";
    }
    if (ext_is(entry->name, ".PY")) {
        return "PY";
    }
    if (ext_is(entry->name, ".C")) {
        return "C";
    }
    if (ext_is(entry->name, ".BIN")) {
        return "BI";
    }
    if (ext_is(entry->name, ".TXT")) {
        return "TX";
    }
    return "FL";
}

static void desktop_draw_icon(int slot, const char *art, const char *label,
                              uint8_t color)
{
    int row, col, x;
    uint8_t edge = (uint8_t)(color & 0xF0u);

    desktop_icon_slot(slot, &row, &col);
    x = col + (ICON_CELL_W - 4) / 2;

    /* Compact 4x2 (32x32 pixel at 8x16) Win98-style small icon. */
    vga_fill_rect(row, x, 2, 4, ' ', color);
    vga_draw_string(row, x, "+--+", edge);
    vga_draw_string(row + 1, x, "|", edge);
    vga_draw_string(row + 1, x + 3, "|", edge);
    draw_text_center_at(row + 1, x + 1, 2, art, color);
    draw_text_center_at(row + 2, col, ICON_CELL_W, label, COL_DESK_TX);
}

static uint8_t desktop_entry_color(const DesktopEntry *entry)
{
    if (entry->attr & FAT_ATTR_DIRECTORY) {
        return 0x67u;   /* folder */
    }
    if (ext_is(entry->name, ".PY")) {
        return 0x27u;
    }
    if (ext_is(entry->name, ".C")) {
        return 0x47u;
    }
    if (ext_is(entry->name, ".BIN")) {
        return 0x57u;
    }
    if (ext_is(entry->name, ".TXT")) {
        return 0x37u;
    }
    return 0x70u;
}

static void desktop_draw_start_button(void)
{
    const int row = 22;
    const int col = 0;
    const int width = 12;

    vga_fill_rect(row, col, 3, width, ' ', COL_WIN);
    vga_draw_string(row, col, "+----------+", COL_WIN);
    vga_draw_string(row + 2, col, "+----------+", COL_WIN);
    vga_draw_string(row + 1, col, "|", COL_WIN);
    vga_draw_string(row + 1, col + width - 1, "|", COL_WIN);
    draw_text_center_at(row + 1, col, width, tr("Start", "开始"), COL_WIN);
}

static void desktop_draw(void)
{
    int i;

    desktop_refresh_desktop_files();

    vga_clear();
    vga_fill_rect(0, 0, VGA_HEIGHT, VGA_WIDTH, ' ', COL_DESK);

    for (i = 0; i < icon_count(); i++) {
        const DesktopIcon *ic = &desktop_icons[i];
        desktop_draw_icon(i, ic->art, tr(ic->label_en, ic->label_zh), ic->color);
    }
    for (i = 0; i < desk_count; i++) {
        desktop_draw_icon(icon_count() + i,
                          desktop_entry_short_tag(&desk_entries[i]),
                          desk_entries[i].name,
                          desktop_entry_color(&desk_entries[i]));
    }

    desktop_draw_start_button();
}

static void wait_any_key(void)
{
    if (mouse_ready()) {
        mouse_enable_pointer();
    }
    for (;;) {
        int c = keyboard_getchar();
        if (c == KEY_MOUSE_CLICK) {
            int r, col;
            mouse_consume_click(&r, &col);
            continue;
        }
        if (c == KEY_MOUSE_RCLICK) {
            int r, col;
            mouse_consume_right_click(&r, &col);
            continue;
        }
        mouse_disable_pointer();
        return;
    }
}

static void screen_question(const char *en, const char *zh, int shutdown)
{
    int c;

    vga_clear();
    vga_set_color(COL_TEXT);
    draw_text_center(10, tr(en, zh), COL_TEXT);
    draw_text_center(12, tr("Press Y to confirm, any other key cancels.",
                            "按 Y 确认，按其他键取消。"), COL_TEXT);
    for (;;) {
        c = keyboard_getchar();
        if (c == KEY_MOUSE_CLICK) {
            int r, col;
            mouse_consume_click(&r, &col);
            continue;
        }
        if (c == KEY_MOUSE_RCLICK) {
            int r, col;
            mouse_consume_right_click(&r, &col);
            continue;
        }
        break;
    }
    if (c == 'y' || c == 'Y') {
        if (shutdown) {
            system_shutdown();
        } else {
            system_reboot();
        }
    }
}

static void desktop_about(void)
{
    vga_clear();
    vga_fill_rect(0, 0, 1, VGA_WIDTH, ' ', COL_BAR);
    vga_draw_string(0, 2, tr("About MiniOS", "关于 MiniOS"), COL_BAR);
    vga_set_color(COL_TEXT);
    vga_writeln("");
    vga_writeln("MiniOS 3.0.1 Desktop");
    vga_writeln(tr("32-bit bare-metal operating system for x86.",
                   "x86 32 位裸机操作系统。"));
    vga_writeln("");
    vga_writeln(tr("New in this build:", "本次更新："));
    vga_writeln(tr("  - BIOS INT 13h disk access: read and write files on USB",
                   "  - BIOS INT 13h 磁盘访问：可直接读写 U 盘文件"));
    vga_writeln(tr("  - C / Python / Text editors save .C / .PY / .TXT files in C:\\Desktop",
                   "  - C / Python / 文本编辑器默认保存 .C / .PY / .TXT 到 C:\\Desktop"));
    vga_writeln(tr("  - Shell icon opens the shell: exit returns to desktop, shutdown powers off",
                   "  - Shell 图标打开 shell：exit 返回桌面，shutdown 关机"));
    vga_writeln(tr("  - MiniOS 3.0.1 desktop: teal background, no taskbar, Start menu",
                   "  - MiniOS 3.0.1 桌面：青色背景、无任务栏、带开始菜单"));
    vga_writeln(tr("  - Files in C:\\Desktop appear as desktop icons",
                   "  - C:\\Desktop 里的文件直接显示为桌面图标"));
    vga_writeln("");
    vga_writeln(tr("Press any key to return to desktop.",
                   "按任意键返回桌面。"));
    wait_any_key();
}

static void desktop_help(void)
{
    vga_clear();
    vga_fill_rect(0, 0, 1, VGA_WIDTH, ' ', COL_BAR);
    vga_draw_string(0, 2, tr("Desktop Help", "桌面帮助"), COL_BAR);
    vga_set_color(COL_TEXT);
    vga_writeln("");
    vga_writeln(tr("Mouse: left-click icons, right-click desktop for menu.",
                   "鼠标：左键打开图标，右键桌面打开菜单。"));
    vga_writeln(tr("Start: click the Start button at the bottom left for the MiniOS Start menu.",
                   "开始菜单：点击左下角“开始”按钮，打开 MiniOS 开始菜单。"));
    vga_writeln(tr("Keyboard: 1-8 open the first 8 icons; arrows work in Files.",
                   "键盘：1-8 打开前 8 个图标，文件管理器用方向键。"));
    vga_writeln(tr("C / Python icons open editors; saved files end in .C / .PY.",
                   "C / Python 图标打开对应编辑器，默认保存为 .C / .PY 后缀。"));
    vga_writeln(tr("Text Editor edits C:\\Desktop files; saved files end in .TXT.",
                   "文本编辑器编辑 C:\\Desktop 文件，默认保存为 .TXT 后缀。"));
    vga_writeln(tr("Right-click desktop: New File / New Folder; right-click file: Rename.",
                   "右键桌面：新建文件/文件夹；右键文件：重命名。"));
    vga_writeln(tr("Files: Enter opens, Backspace goes up, C/D switch drive, Esc exits.",
                   "文件：Enter 打开，退格 上级，C/D 切换盘符，Esc 退出。"));
    vga_writeln(tr("Shell: exit returns to desktop; shutdown powers off (ACPI S5).",
                   "Shell：exit 返回桌面；shutdown 关机（ACPI S5）。"));
    vga_writeln("");
    vga_writeln(tr("Press any key to return to desktop.",
                   "按任意键返回桌面。"));
    wait_any_key();
}

#define FM_MAX 128
typedef struct {
    char name[13];
    uint8_t attr;
    uint32_t size;
} FmEntry;

static FmEntry fm_entries[FM_MAX];
static int fm_count;

static int fm_collect(const FatDirEntry *entry, uint32_t index, void *context)
{
    uint8_t first = (uint8_t)entry->name[0];

    (void)index;
    (void)context;

    if (first == 0x00 || first == 0xE5 || first == '.') {
        return 0;
    }
    if (entry->attributes & FAT_ATTR_VOLUME_ID) {
        return 0;
    }
    if (fm_count >= FM_MAX) {
        return 1;
    }

    memset(&fm_entries[fm_count], 0, sizeof(fm_entries[0]));
    format_83_name(entry, fm_entries[fm_count].name);
    fm_entries[fm_count].attr = entry->attributes;
    fm_entries[fm_count].size = entry->file_size;
    fm_count++;
    return 0;
}

static void fm_refresh(void)
{
    fm_count = 0;
    if (fat_current_drive() >= 0) {
        fat_dir_foreach(fat_current()->current_directory, fm_collect, 0);
    }
}

static void fm_put_uint(int row, int col, uint32_t value, uint8_t color)
{
    char buf[12];
    int pos = 0;
    if (value == 0) {
        buf[pos++] = '0';
    } else {
        char tmp[12];
        int n = 0;
        while (value > 0) {
            tmp[n++] = (char)('0' + value % 10);
            value /= 10;
        }
        while (n > 0) {
            buf[pos++] = tmp[--n];
        }
    }
    buf[pos] = '\0';
    vga_draw_string(row, col, buf, color);
}

static void fm_draw(int selected, int top)
{
    int row;
    int drive = fat_current_drive();

    vga_clear();
    vga_fill_rect(0, 0, 1, VGA_WIDTH, ' ', COL_BAR);
    vga_draw_string(0, 2, tr("Files", "文件管理器"), COL_BAR);
    vga_draw_string(0, 18, drive == 0 ? "C:" : (drive == 1 ? "D:" : "?:"), COL_BAR);
    vga_draw_string(0, 22, fat_current_path(), COL_BAR);

    vga_set_color(COL_TEXT);
    if (drive < 0) {
        vga_draw_string(3, 4,
            tr("Disk not mounted. Press Esc to return.",
               "磁盘未挂载，按 Esc 返回桌面。"), COL_TEXT);
    } else if (fm_count == 0) {
        vga_draw_string(3, 4, tr("(empty directory)", "（空文件夹）"), COL_TEXT);
    } else {
        for (row = 0; row < 20 && top + row < fm_count; row++) {
            int idx = top + row;
            uint8_t color = (idx == selected) ? COL_SEL : COL_TEXT;
            int screen_row = 2 + row;
            vga_fill_rect(screen_row, 0, 1, VGA_WIDTH, ' ', color);
            if (fm_entries[idx].attr & FAT_ATTR_DIRECTORY) {
                vga_draw_string(screen_row, 2, "[DIR]", color);
            } else {
                vga_draw_string(screen_row, 2, "     ", color);
            }
            vga_draw_string(screen_row, 9, fm_entries[idx].name, color);
            if ((fm_entries[idx].attr & FAT_ATTR_DIRECTORY) == 0) {
                fm_put_uint(screen_row, 28, fm_entries[idx].size, color);
            }
        }
    }

    vga_fill_rect(22, 0, 1, VGA_WIDTH, ' ', COL_BAR);
    vga_draw_string(22, 2,
        tr("Enter open  Backspace up  C/D switch drive  Esc desktop",
           "Enter 打开  退格 上级  C/D 切换盘符  Esc 桌面"), COL_BAR);
    vga_fill_rect(23, 0, 1, VGA_WIDTH, ' ', COL_BAR);
    vga_draw_string(23, 2,
        tr("Up/Down select  (content is read and saved through BIOS disk)",
           "上下键 选择  （内容通过 BIOS 磁盘读写）"), COL_BAR);
}

static void desktop_files(void)
{
    int selected = 0;
    int top = 0;

    fm_refresh();
    if (mouse_ready()) {
        mouse_enable_pointer();
    }
    for (;;) {
        int c;
        int clicked = 0;
        int click_row = 0, click_col = 0;

        if (mouse_ready()) {
            mouse_erase();
        }
        fm_draw(selected, top);
        if (mouse_ready()) {
            mouse_render();
        }

        c = keyboard_getchar();
        if (c == KEY_MOUSE_RCLICK) {
            mouse_consume_right_click(&click_row, &click_col);
            continue;
        }
        if (c == KEY_MOUSE_CLICK) {
            clicked = mouse_consume_click(&click_row, &click_col);
            if (!clicked) {
                continue;
            }
            if (click_row >= 2 && click_row <= 21 && click_col < 78) {
                int idx = top + (click_row - 2);
                if (idx >= 0 && idx < fm_count) {
                    if (idx == selected) {
                        c = '\n';
                    } else {
                        selected = idx;
                        continue;
                    }
                }
            }
            continue;
        }

        if (c == KEY_ESC) {
            break;
        }
        if (c == KEY_UP) {
            if (selected > 0) {
                selected--;
                if (selected < top) {
                    top = selected;
                }
            }
            continue;
        }
        if (c == KEY_DOWN) {
            if (selected + 1 < fm_count) {
                selected++;
                if (selected >= top + 20) {
                    top = selected - 19;
                }
            }
            continue;
        }
        if (c == KEY_PAGE_UP) {
            selected -= 20;
            if (selected < 0) {
                selected = 0;
            }
            if (selected < top) {
                top = selected;
            }
            continue;
        }
        if (c == KEY_PAGE_DOWN) {
            selected += 20;
            if (selected >= fm_count) {
                selected = fm_count > 0 ? fm_count - 1 : 0;
            }
            if (selected >= top + 20) {
                top = selected - 19;
            }
            continue;
        }
        if (c == 'c' || c == 'C') {
            if (fat_select(0) == 0) {
                selected = 0;
                top = 0;
                fm_refresh();
            }
            continue;
        }
        if (c == 'd' || c == 'D') {
            if (fat_select(1) == 0) {
                selected = 0;
                top = 0;
                fm_refresh();
            }
            continue;
        }
        if (c == '\b' || c == KEY_LEFT) {
            if (fat_current_drive() >= 0 && fat_current()->current_directory != 0) {
                if (fat_change_directory("..") == 0) {
                    selected = 0;
                    top = 0;
                    fm_refresh();
                }
            }
            continue;
        }
        if (c == '\n') {
            if (fat_current_drive() < 0 || selected < 0 || selected >= fm_count) {
                continue;
            }
            if (fm_entries[selected].attr & FAT_ATTR_DIRECTORY) {
                if (fat_change_directory(fm_entries[selected].name) == 0) {
                    selected = 0;
                    top = 0;
                    fm_refresh();
                }
            } else {
                char name[16];
                strncpy(name, fm_entries[selected].name, sizeof(name) - 1);
                name[sizeof(name) - 1] = '\0';
                if (mouse_ready()) {
                    mouse_disable_pointer();
                }
                editor_run(name);
                if (mouse_ready()) {
                    mouse_enable_pointer();
                }
                fm_refresh();
            }
            continue;
        }
    }
    if (mouse_ready()) {
        mouse_disable_pointer();
    }
}

/* ------------------------------------------------------------------ *
 * Prompts and launchers for the desktop icons
 * ------------------------------------------------------------------ */

static int prompt_filename(const char *title_en, const char *title_zh,
                           const char *line1_en, const char *line1_zh,
                           const char *line2_en, const char *line2_zh,
                           const char *def, char *out, int out_size)
{
    int result;

    vga_clear();
    vga_fill_rect(0, 0, 1, VGA_WIDTH, ' ', COL_BAR);
    vga_draw_string(0, 2, tr(title_en, title_zh), COL_BAR);
    vga_set_color(COL_TEXT);
    vga_writeln("");
    vga_writeln(tr(line1_en, line1_zh));
    vga_writeln(tr(line2_en, line2_zh));
    vga_write("> ");
    result = keyboard_read_line_ex(out, out_size);
    if (result == KEY_LINE_CTRL_Z) {
        return -1;
    }
    if (out[0] == '\0') {
        strncpy(out, def, (size_t)out_size - 1);
        out[out_size - 1] = '\0';
    }
    return 0;
}

static void desktop_notepad(void)
{
    char name[64];
    int result;

    vga_clear();
    vga_fill_rect(0, 0, 1, VGA_WIDTH, ' ', COL_BAR);
    vga_draw_string(0, 2, tr("Notepad - new / open file", "记事本 - 新建/打开文件"), COL_BAR);
    vga_set_color(COL_TEXT);
    vga_writeln("");
    vga_writeln(tr("Enter a file name (8.3, e.g. NOTE.TXT).",
                   "输入文件名（8.3 格式，例如 NOTE.TXT）。"));
    vga_writeln(tr("Press Enter for NOTE.TXT, Ctrl+Z to cancel.",
                   "直接回车使用 NOTE.TXT，Ctrl+Z 取消。"));
    vga_write("> ");
    result = keyboard_read_line_ex(name, sizeof(name));
    if (result == KEY_LINE_CTRL_Z) {
        return;
    }
    if (name[0] == '\0') {
        strcpy(name, "NOTE.TXT");
    }
    editor_run(name);
}

static void desktop_editor_prompt(const char *title_en, const char *title_zh,
                                  const char *line1_en, const char *line1_zh,
                                  const char *line2_en, const char *line2_zh,
                                  const char *def_name, const char *ext,
                                  const char *ed_title_en,
                                  const char *ed_title_zh)
{
    char input[64];
    uint32_t cluster;

    if (prompt_filename(title_en, title_zh,
                        line1_en, line1_zh,
                        line2_en, line2_zh,
                        def_name, input, sizeof(input)) != 0) {
        return;
    }
    if (desktop_enter_desktop(&cluster) != 0) {
        vga_clear();
        vga_set_color(COL_TEXT);
        vga_writeln(tr("Cannot open C:\\Desktop on the disk.",
                       "无法打开磁盘上的 C:\\Desktop。"));
        vga_writeln(tr("Press any key to return to desktop.",
                       "按任意键返回桌面。"));
        wait_any_key();
        return;
    }
    editor_run_ext(input, ext, ed_title_en, ed_title_zh);
}

static void desktop_text_editor(void)
{
    desktop_editor_prompt("Text Editor - C:\\Desktop",
                          "文本编辑器 - C:\\Desktop",
                          "Enter a file name (8.3); .TXT is added by default.",
                          "输入文件名（8.3 格式），默认自动加 .TXT 后缀。",
                          "Press Enter for NOTE.TXT, Ctrl+Z to cancel.",
                          "直接回车使用 NOTE.TXT，Ctrl+Z 取消。",
                          "NOTE.TXT", ".TXT",
                          "Text Editor: ", "文本编辑器：");
}

static void desktop_c_editor(void)
{
    desktop_editor_prompt("C Editor - C:\\Desktop",
                          "C 编辑器 - C:\\Desktop",
                          "Enter a C file name (8.3); .C is added by default.",
                          "输入 C 文件名（8.3 格式），默认自动加 .C 后缀。",
                          "Press Enter for NEW.C, Ctrl+Z to cancel.",
                          "直接回车使用 NEW.C，Ctrl+Z 取消。",
                          "NEW.C", ".C",
                          "C Editor: ", "C 编辑器：");
}

static void desktop_python_editor(void)
{
    desktop_editor_prompt("Python Editor - C:\\Desktop",
                          "Python 编辑器 - C:\\Desktop",
                          "Enter a Python file name (8.3); .PY is added by default.",
                          "输入 Python 文件名（8.3 格式），默认自动加 .PY 后缀。",
                          "Press Enter for NEW.PY, Ctrl+Z to cancel.",
                          "直接回车使用 NEW.PY，Ctrl+Z 取消。",
                          "NEW.PY", ".PY",
                          "Python Editor: ", "Python 编辑器：");
}

static void desktop_run_app_icon(const char *filename, int argc, const char **argv)
{
    int code;

    if (desktop_enter_root() != 0) {
        vga_clear();
        vga_set_color(COL_TEXT);
        vga_writeln(tr("C: is not mounted.", "C: 盘未挂载。"));
        wait_any_key();
        return;
    }
    vga_clear();
    vga_set_color(COL_TEXT);
    code = app_run_argv(filename, argc, argv);
    vga_set_color(COL_TEXT);
    if (lang_get() == LANG_ZH) {
        lang_font_mode_apply();
    }
    if (code == -1) {
        vga_write(tr("Cannot open ", "无法打开 "));
        vga_writeln(filename);
    } else if (code == -2) {
        vga_writeln(tr("File too large (limit 256 KB).",
                       "文件太大（上限 256 KB）。"));
    } else if (code == -3) {
        vga_writeln(tr("Application read error.", "应用读取失败。"));
    }
    vga_writeln("");
    vga_writeln(tr("Press any key to return to desktop.",
                   "按任意键返回桌面。"));
    wait_any_key();
}

/* ------------------------------------------------------------------ *
 * Files shown at the bottom of the desktop (C:\Desktop)
 * ------------------------------------------------------------------ */

static void desktop_open_entry(const DesktopEntry *item)
{
    char name[16];
    uint32_t dir;

    strncpy(name, item->name, sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';

    if (item->attr & FAT_ATTR_DIRECTORY) {
        if (desktop_enter_desktop(&dir) == 0 &&
            fat_change_directory(name) == 0) {
            desktop_files();
        }
        return;
    }

    if (desktop_enter_desktop(&dir) != 0) {
        return;
    }

    if (ext_is(name, ".BIN")) {
        int code;
        vga_clear();
        vga_set_color(COL_TEXT);
        code = app_run_argv(name, 0, 0);
        vga_set_color(COL_TEXT);
        if (lang_get() == LANG_ZH) {
            lang_font_mode_apply();
        }
        if (code == -1) {
            vga_write(tr("Cannot open ", "无法打开 "));
            vga_writeln(name);
        } else if (code < 0) {
            vga_writeln(tr("Application could not be read.",
                           "应用读取失败。"));
        }
        vga_writeln("");
        vga_writeln(tr("Press any key to return to desktop.",
                       "按任意键返回桌面。"));
        wait_any_key();
        return;
    }

    if (ext_is(name, ".C")) {
        editor_run_ext(name, ".C", "C Editor: ", "C 编辑器：");
        return;
    }
    if (ext_is(name, ".PY")) {
        editor_run_ext(name, ".PY", "Python Editor: ", "Python 编辑器：");
        return;
    }
    if (ext_is(name, ".TXT")) {
        editor_run_ext(name, ".TXT", "Text Editor: ", "文本编辑器：");
        return;
    }

    /* Other files open in the generic editor. */
    editor_run(name);
}

/* ------------------------------------------------------------------ *
 * Right-click context menu
 * ------------------------------------------------------------------ */

#define MENU_ITEMS 5
#define MENU_WIDTH 28
#define MENU_HEIGHT (MENU_ITEMS + 2)

enum {
    MENU_CANCEL = 0,
    MENU_NEW_FILE = 1,
    MENU_NEW_TEXT = 2,
    MENU_NEW_FOLDER = 3,
    MENU_OPEN_DESKTOP = 4,
    MENU_REFRESH = 5
};

static const char *menu_item_en[MENU_ITEMS] = {
    "New File...",
    "New Text Document",
    "New Folder",
    "Open Desktop Folder",
    "Refresh Desktop"
};

static const char *menu_item_zh[MENU_ITEMS] = {
    "新建文件...",
    "新建文本文档",
    "新建文件夹",
    "打开 Desktop 文件夹",
    "刷新桌面"
};

static void menu_draw_box(int row, int col, int selected)
{
    char border[MENU_WIDTH + 1];
    int i;

    border[0] = '+';
    for (i = 1; i < MENU_WIDTH - 1; i++) {
        border[i] = '-';
    }
    border[MENU_WIDTH - 1] = '+';
    border[MENU_WIDTH] = '\0';

    vga_fill_rect(row, col, MENU_HEIGHT, MENU_WIDTH, ' ', COL_BAR);
    vga_draw_string(row, col, border, COL_BAR);
    vga_draw_string(row + MENU_HEIGHT - 1, col, border, COL_BAR);
    for (i = 0; i < MENU_ITEMS; i++) {
        int line_row = row + 1 + i;
        uint8_t color = (i == selected) ? COL_WIN_SEL : COL_WIN;
        vga_fill_rect(line_row, col + 1, 1, MENU_WIDTH - 2, ' ', color);
        vga_draw_string(line_row, col + 1, " ", color);
        /* 25 columns available between the space and border. */
        vga_draw_string(line_row, col + 2,
                        tr(menu_item_en[i], menu_item_zh[i]), color);
        vga_draw_string(line_row, col, "|", COL_BAR);
        vga_draw_string(line_row, col + MENU_WIDTH - 1, "|", COL_BAR);
    }
}

static int desktop_context_menu(int click_row, int click_col)
{
    int row = click_row;
    int col = click_col;
    int selected = 0;

    if (row + MENU_HEIGHT > 24) {
        row = 24 - MENU_HEIGHT;
    }
    if (row < 0) {
        row = 0;
    }
    if (col + MENU_WIDTH > VGA_WIDTH) {
        col = VGA_WIDTH - MENU_WIDTH;
    }
    if (col < 0) {
        col = 0;
    }

    for (;;) {
        int c;

        if (mouse_ready()) {
            mouse_erase();
        }
        desktop_draw();
        menu_draw_box(row, col, selected);
        if (mouse_ready()) {
            mouse_render();
        }

        c = keyboard_getchar();
        if (c == KEY_MOUSE_CLICK) {
            int cr = 0, cc = 0;
            if (mouse_consume_click(&cr, &cc)) {
                if (cr >= row + 1 && cr <= row + MENU_ITEMS &&
                    cc >= col && cc < col + MENU_WIDTH) {
                    return cr - row;
                }
                if (!(cr >= row && cr < row + MENU_HEIGHT &&
                      cc >= col && cc < col + MENU_WIDTH)) {
                    return MENU_CANCEL;
                }
            }
            continue;
        }
        if (c == KEY_MOUSE_RCLICK) {
            int cr = 0, cc = 0;
            mouse_consume_right_click(&cr, &cc);
            continue;
        }
        if (c == KEY_ESC) {
            return MENU_CANCEL;
        }
        if (c == KEY_UP || c == 'w' || c == 'W') {
            selected = (selected + MENU_ITEMS - 1) % MENU_ITEMS;
            continue;
        }
        if (c == KEY_DOWN || c == 's' || c == 'S') {
            selected = (selected + 1) % MENU_ITEMS;
            continue;
        }
        if (c == '\n' || c == '\r') {
            return selected + 1;
        }
    }
}

static void desktop_numbered_name(char *out, const char *base, int number)
{
    char digits[8];
    int n = 0;
    int len;

    strcpy(out, base);
    if (number > 1) {
        while (number > 0 && n < 7) {
            digits[n++] = (char)('0' + number % 10);
            number /= 10;
        }
        len = (int)strlen(out);
        while (n > 0) {
            out[len++] = digits[--n];
        }
        out[len] = '\0';
    }
}

static void desktop_show_error(const char *en, const char *zh)
{
    vga_clear();
    vga_set_color(COL_TEXT);
    vga_writeln(tr(en, zh));
    vga_writeln(tr("Press any key to return to desktop.",
                   "按任意键返回桌面。"));
    wait_any_key();
}

/* Validate an 8.3 name typed by the user.  Letters are upper-cased; only
   ASCII letters, digits, '_' and '-' are accepted.  For files, a missing
   extension gets default_ext (when given); for folders dots are rejected. */
static int desktop_build_name(const char *input, int is_dir,
                              const char *default_ext,
                              char *out, int out_size)
{
    char tmp[32];
    int len = (int)strlen(input);
    int dot = -1;
    int dots = 0;
    int base_len;
    int ext_len;
    int i;

    if (len <= 0 || len >= (int)sizeof(tmp)) {
        return -1;
    }
    for (i = 0; i < len; i++) {
        char c = input[i];

        if (c == '.') {
            dot = i;
            dots++;
            tmp[i] = '.';
        } else if (c >= 'a' && c <= 'z') {
            tmp[i] = (char)(c - 'a' + 'A');
        } else if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '_' || c == '-') {
            tmp[i] = c;
        } else {
            return -1;
        }
    }
    tmp[len] = '\0';

    if (dots > 1 || dot == 0 || (dot >= 0 && dot == len - 1)) {
        return -1;
    }
    if (is_dir && dot >= 0) {
        return -1;
    }

    base_len = (dot >= 0) ? dot : len;
    ext_len = (dot >= 0) ? (len - dot - 1) : 0;
    if (base_len < 1 || base_len > 8 || ext_len > 3) {
        return -1;
    }

    if (!is_dir && dot < 0 && default_ext != 0 && default_ext[0] != '\0') {
        int el = (int)strlen(default_ext);

        if (el < 1 || el > 3 || len + 1 + el >= (int)sizeof(tmp)) {
            return -1;
        }
        tmp[len++] = '.';
        for (i = 0; i < el; i++) {
            char c = default_ext[i];

            if (c >= 'a' && c <= 'z') {
                c = (char)(c - 'a' + 'A');
            }
            tmp[len++] = c;
        }
        tmp[len] = '\0';
    }

    if (len > 12 || len + 1 > out_size) {
        return -1;
    }
    strcpy(out, tmp);
    return 0;
}

static void desktop_current_ext(const char *name, char *ext, int ext_size)
{
    const char *dot = 0;

    ext[0] = '\0';
    for (const char *p = name; *p != '\0'; p++) {
        if (*p == '.') {
            dot = p;
        }
    }
    if (dot != 0) {
        strncpy(ext, dot + 1, (size_t)ext_size - 1);
        ext[ext_size - 1] = '\0';
    }
}

static void desktop_name_error(void)
{
    desktop_show_error("Invalid 8.3 name (1-8 chars, optional .EXT 1-3).",
                       "名称不符合 8.3 格式（主名 1-8 位，后缀 1-3 位）。");
}

/* Right-click desktop -> New File...: create an empty named file in
   C:\Desktop and return to the desktop (no editor is opened). */
static void desktop_new_file(void)
{
    char input[64];
    char name[32];
    uint32_t dir;
    FatDirEntry entry;
    uint32_t index;

    if (prompt_filename("New File - C:\\Desktop",
                        "新建文件 - C:\\Desktop",
                        "Enter a file name (8.3, e.g. NEW.TXT).",
                        "输入文件名（8.3 格式，例如 NEW.TXT）。",
                        "Press Enter for NEW.TXT, Ctrl+Z to cancel.",
                        "直接回车使用 NEW.TXT，Ctrl+Z 取消。",
                        "NEW.TXT", input, sizeof(input)) != 0) {
        return;
    }
    if (desktop_build_name(input, 0, "TXT", name, sizeof(name)) != 0) {
        desktop_name_error();
        return;
    }
    if (desktop_enter_desktop(&dir) != 0) {
        desktop_show_error("Cannot open or create C:\\Desktop.",
                           "无法打开或创建 C:\\Desktop。");
        return;
    }
    if (fat_find_entry(dir, name, &entry, &index) == 0) {
        desktop_enter_root();
        desktop_show_error("A file or folder with that name already exists.",
                           "已经有同名文件或文件夹了。");
        return;
    }
    if (fat_write_file(dir, name, "", 0) != 0) {
        desktop_enter_root();
        desktop_show_error("Failed to create the file.",
                           "新建文件失败。");
        return;
    }
    desktop_enter_root();
}

/* Rename a desktop file or folder (never .BIN programs).  Typing just a
   base name keeps the current extension; typing BASE.EXT changes both. */
static void desktop_rename_entry(const DesktopEntry *item)
{
    char old_name[16];
    char input[64];
    char new_name[32];
    char keep_ext[8];
    uint32_t dir;
    FatDirEntry entry;
    uint32_t index;
    int is_dir;
    int result;

    strncpy(old_name, item->name, sizeof(old_name) - 1);
    old_name[sizeof(old_name) - 1] = '\0';
    is_dir = (item->attr & FAT_ATTR_DIRECTORY) != 0;

    if (!is_dir && ext_is(old_name, ".BIN")) {
        return;
    }
    if (desktop_enter_desktop(&dir) != 0) {
        desktop_show_error("Cannot open C:\\Desktop.",
                           "无法打开 C:\\Desktop。");
        return;
    }

    desktop_current_ext(old_name, keep_ext, sizeof(keep_ext));

    vga_clear();
    vga_fill_rect(0, 0, 1, VGA_WIDTH, ' ', COL_BAR);
    vga_draw_string(0, 2, tr("Rename - C:\\Desktop", "重命名 - C:\\Desktop"), COL_BAR);
    vga_set_color(COL_TEXT);
    vga_writeln("");
    vga_write(tr("Current name: ", "当前名称："));
    vga_writeln(old_name);
    if (is_dir) {
        vga_writeln(tr("Enter a new folder name (1-8 chars).",
                       "输入新文件夹名（1-8 位）。"));
    } else {
        vga_writeln(tr("Enter new name (NEW keeps suffix; NEW.EXT changes it).",
                       "输入新文件名（只写新名保留后缀，新名.新后缀 可改后缀）。"));
    }
    vga_writeln(tr("Ctrl+Z to cancel.", "Ctrl+Z 取消。"));
    vga_write("> ");
    result = keyboard_read_line_ex(input, sizeof(input));
    if (result == KEY_LINE_CTRL_Z || input[0] == '\0') {
        desktop_enter_root();
        return;
    }

    if (desktop_build_name(input, is_dir, is_dir ? 0 : keep_ext,
                           new_name, sizeof(new_name)) != 0) {
        desktop_enter_root();
        desktop_name_error();
        return;
    }
    if (strcmp(new_name, old_name) == 0) {
        desktop_enter_root();
        return;
    }
    if (fat_find_entry(dir, new_name, &entry, &index) == 0) {
        desktop_enter_root();
        desktop_show_error("A file or folder with that name already exists.",
                           "已经有同名文件或文件夹了。");
        return;
    }

    result = fat_rename(dir, old_name, new_name);
    desktop_enter_root();
    if (result != 0) {
        if (result == -3) {
            desktop_show_error("A file or folder with that name already exists.",
                               "已经有同名文件或文件夹了。");
        } else {
            desktop_show_error("Failed to rename the item.",
                               "重命名失败。");
        }
    }
}

/* Create a unique NEW*.TXT in C:\Desktop and open it in the editor. */
static void desktop_new_text_document(void)
{
    uint32_t dir;
    FatDirEntry entry;
    uint32_t index;
    char name[16];
    char candidate[16];
    int found = 0;

    if (desktop_find_desktop(&dir, 1) != 0) {
        desktop_show_error("Cannot open or create C:\\Desktop.",
                           "无法打开或创建 C:\\Desktop。");
        return;
    }
    for (int i = 1; i <= 999; i++) {
        desktop_numbered_name(candidate, "NEW", i);
        strcat(candidate, ".TXT");
        if (!desktop_file_exists(dir, candidate)) {
            strcpy(name, candidate);
            found = 1;
            break;
        }
    }
    if (!found) {
        desktop_show_error("No free file name in C:\\Desktop.",
                           "C:\\Desktop 里没有可用文件名了。");
        return;
    }
    if (fat_write_file(dir, name, "", 0) != 0) {
        desktop_show_error("Failed to create the text document.",
                           "新建文本文档失败。");
        return;
    }
    if (desktop_enter_desktop(&dir) != 0) {
        desktop_show_error("Cannot enter C:\\Desktop.",
                           "无法进入 C:\\Desktop。");
        return;
    }
    (void)entry;
    (void)index;
    editor_run_ext(name, ".TXT", "Text Editor: ", "文本编辑器：");
}

static void desktop_new_folder(void)
{
    uint32_t dir;
    char candidate[16];
    int found = 0;

    if (desktop_find_desktop(&dir, 1) != 0) {
        desktop_show_error("Cannot open or create C:\\Desktop.",
                           "无法打开或创建 C:\\Desktop。");
        return;
    }
    for (int i = 1; i <= 99; i++) {
        desktop_numbered_name(candidate, "NEWDIR", i);
        {
            FatDirEntry entry;
            uint32_t index;
            if (fat_find_entry(dir, candidate, &entry, &index) != 0) {
                if (fat_make_directory(dir, candidate) == 0) {
                    found = 1;
                }
                break;
            }
        }
    }
    if (!found) {
        desktop_show_error("Failed to create the new folder.",
                           "新建文件夹失败。");
    }
}

static void desktop_open_desktop_folder(void)
{
    uint32_t dir;

    if (desktop_enter_desktop(&dir) != 0) {
        desktop_show_error("Cannot open C:\\Desktop.",
                           "无法打开 C:\\Desktop。");
        return;
    }
    desktop_files();
}

static void desktop_do_menu_action(int action)
{
    switch (action) {
    case MENU_NEW_FILE:
        desktop_new_file();
        break;
    case MENU_NEW_TEXT:
        desktop_new_text_document();
        break;
    case MENU_NEW_FOLDER:
        desktop_new_folder();
        break;
    case MENU_OPEN_DESKTOP:
        desktop_open_desktop_folder();
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ *
 * Win98-style Start menu (no taskbar: only a standalone Start button)
 * ------------------------------------------------------------------ */

#define START_MAIN_W   22
#define START_MAIN_H   11
#define START_MAIN_ROW 11
#define START_MAIN_COL 0
#define START_SUB_W    30
#define START_SUB_COL  START_MAIN_W
#define START_FILE_BASE 100

enum {
    START_SUB_NONE = 0,
    START_SUB_PROGRAMS = 1,
    START_SUB_DOCS = 2,
    START_SUB_SETTINGS = 3,
    START_SUB_POWER = 4
};

typedef struct {
    const char *en;
    const char *zh;
    int action;
    int sub;
    int sep;
} StartItem;

static const StartItem start_main_items[] = {
    { "Programs(P)",  "程序(P)",     0, START_SUB_PROGRAMS, 0 },
    { "Documents(D)", "文档(D)",     0, START_SUB_DOCS,     0 },
    { "Settings(S)",  "设置(S)",     0, START_SUB_SETTINGS, 0 },
    { "Find(F)...",   "查找(F)...",  ICON_FILES, 0, 0 },
    { "Help(H)",      "帮助(H)",     ICON_HELP,  0, 0 },
    { "",             "",            0, 0, 1 },
    { "Run(R)...",    "运行(R)...",  ICON_SHELL, 0, 0 },
    { "",             "",            0, 0, 1 },
    { "Shut Down(U)...", "关闭系统(U)...", 0, START_SUB_POWER, 0 },
};

static const StartItem start_program_items[] = {
    { "Shell",        "Shell",       ICON_SHELL,  0, 0 },
    { "Files",        "我的文件",    ICON_FILES,  0, 0 },
    { "Notepad",      "记事本",      ICON_NOTEPAD,0, 0 },
    { "C Editor",     "C 编辑器",    ICON_C,      0, 0 },
    { "Py Editor",    "Py 编辑器",   ICON_PY,     0, 0 },
    { "Text Editor",  "文本编辑器",  ICON_EDITOR, 0, 0 },
    { "About MiniOS", "关于 MiniOS", ICON_ABOUT,  0, 0 },
    { "Help",         "帮助",        ICON_HELP,   0, 0 },
    { "HELLO.BIN",    "HELLO.BIN",   ICON_HELLO,  0, 0 },
    { "INFO.BIN",     "INFO.BIN",    ICON_INFO,   0, 0 },
    { "GFX.BIN",      "GFX.BIN",     ICON_GFX,    0, 0 },
    { "SOUND.BIN",    "SOUND.BIN",   ICON_SOUND,  0, 0 },
    { "CONV.BIN",     "CONV.BIN",    ICON_CONV,   0, 0 },
    { "Chat",         "聊天",        ICON_CHAT,   0, 0 },
    { "Disk",         "磁盘管理",    ICON_DISK,   0, 0 },
};

static const StartItem start_settings_items[] = {
    { "Language",     "切换语言",    ICON_LANG,  0, 0 },
    { "",             "",            ICON_UPD_AUTO, 0, 0 },  /* label drawn dynamically */
    { "Check updates", "立即检查更新", ICON_UPD_NOW, 0, 0 },
    { "About MiniOS", "关于 MiniOS", ICON_ABOUT, 0, 0 },
};

static const StartItem start_power_items[] = {
    { "Shut down", "关机", ICON_POWER,  0, 0 },
    { "Restart",   "重启", ICON_REBOOT, 0, 0 },
};

static int start_main_count(void)
{
    return (int)(sizeof(start_main_items) / sizeof(start_main_items[0]));
}

static int start_program_count(void)
{
    return (int)(sizeof(start_program_items) / sizeof(start_program_items[0]));
}

static int start_settings_count(void)
{
    return (int)(sizeof(start_settings_items) / sizeof(start_settings_items[0]));
}

static int start_power_count(void)
{
    return (int)(sizeof(start_power_items) / sizeof(start_power_items[0]));
}

static int start_sub_count(int kind, int doc_count)
{
    switch (kind) {
    case START_SUB_PROGRAMS:
        return start_program_count();
    case START_SUB_DOCS:
        return doc_count > 0 ? doc_count : 1;
    case START_SUB_SETTINGS:
        return start_settings_count();
    case START_SUB_POWER:
        return start_power_count();
    default:
        return 0;
    }
}

static int start_sub_height(int kind, int doc_count)
{
    return start_sub_count(kind, doc_count) + 2;
}

static void start_draw_frame(int row, int col, int height, int width)
{
    char border[64];
    int i;

    border[0] = '+';
    for (i = 1; i < width - 1; i++) {
        border[i] = '-';
    }
    border[width - 1] = '+';
    border[width] = '\0';

    vga_fill_rect(row, col, height, width, ' ', COL_WIN);
    vga_draw_string(row, col, border, COL_WIN);
    vga_draw_string(row + height - 1, col, border, COL_WIN);
    for (i = 1; i < height - 1; i++) {
        vga_draw_string(row + i, col, "|", COL_WIN);
        vga_draw_string(row + i, col + width - 1, "|", COL_WIN);
    }
}

static void start_draw_main(int row, int col, int selected)
{
    int n = start_main_count();
    int i;

    start_draw_frame(row, col, START_MAIN_H, START_MAIN_W);

    /* MiniOS 3.0: plain menu, no Windows-98-style vertical brand strip. */
    for (i = 0; i < n; i++) {
        int r = row + 1 + i;
        if (start_main_items[i].sep) {
            char dashes[START_MAIN_W];
            int k, len = START_MAIN_W - 2;
            for (k = 0; k < len; k++) {
                dashes[k] = '-';
            }
            dashes[len] = '\0';
            vga_draw_string(r, col + 1, dashes, COL_WIN);
            continue;
        }
        {
            uint8_t color = (i == selected) ? COL_WIN_SEL : COL_WIN;
            vga_fill_rect(r, col + 1, 1, START_MAIN_W - 2, ' ', color);
            vga_draw_string(r, col + 2,
                            tr(start_main_items[i].en, start_main_items[i].zh),
                            color);
            if (start_main_items[i].sub) {
                vga_draw_string(r, col + START_MAIN_W - 3, ">", color);
            }
        }
    }
}

static void start_draw_sub(int row, int col, int kind, int selected,
                           int doc_count)
{
    int h = start_sub_height(kind, doc_count);
    int n = start_sub_count(kind, doc_count);
    int i;

    start_draw_frame(row, col, h, START_SUB_W);

    if (kind == START_SUB_DOCS && doc_count == 0) {
        vga_draw_string(row + 1, col + 2, tr("(empty)", "（空）"), COL_WIN);
        return;
    }

    for (i = 0; i < n; i++) {
        int r = row + 1 + i;
        uint8_t color = (i == selected) ? COL_WIN_SEL : COL_WIN;
        vga_fill_rect(r, col + 1, 1, START_SUB_W - 2, ' ', color);

        if (kind == START_SUB_PROGRAMS) {
            vga_draw_string(r, col + 2,
                            tr(start_program_items[i].en, start_program_items[i].zh),
                            color);
        } else if (kind == START_SUB_SETTINGS) {
            const StartItem *it = &start_settings_items[i];
            if (it->action == ICON_UPD_AUTO) {
                const char *lbl = update_auto_enabled()
                    ? tr("Boot auto-update: ON", "开机自动检查更新：开")
                    : tr("Boot auto-update: OFF", "开机自动检查更新：关");
                vga_draw_string(r, col + 2, lbl, color);
            } else {
                vga_draw_string(r, col + 2, tr(it->en, it->zh), color);
            }
        } else if (kind == START_SUB_POWER) {
            vga_draw_string(r, col + 2,
                            tr(start_power_items[i].en, start_power_items[i].zh),
                            color);
        } else if (kind == START_SUB_DOCS) {
            vga_draw_string(r, col + 2, desktop_entry_tag(&desk_entries[i]), color);
            vga_draw_string(r, col + 8, desk_entries[i].name, color);
        }
    }
}

static int start_next_main(int current, int delta)
{
    int n = start_main_count();
    int i = current;
    int guard = 0;

    do {
        i = (i + delta + n) % n;
        guard++;
    } while (start_main_items[i].sep && guard < n);
    return i;
}

static int start_sub_choose(int kind, int selected)
{
    if (kind == START_SUB_PROGRAMS) {
        return start_program_items[selected].action;
    }
    if (kind == START_SUB_SETTINGS) {
        return start_settings_items[selected].action;
    }
    if (kind == START_SUB_POWER) {
        return start_power_items[selected].action;
    }
    return 0;
}

static int desktop_start_menu(void)
{
    int main_sel = 0;
    int sub = START_SUB_NONE;
    int sub_sel = 0;
    int doc_count = desk_count;

    while (start_main_items[main_sel].sep) {
        main_sel++;
    }

    for (;;) {
        int c;
        int sub_row = 0;
        int sub_h = 0;
        int sub_col = START_SUB_COL;

        if (mouse_ready()) {
            mouse_erase();
        }
        desktop_draw();
        start_draw_main(START_MAIN_ROW, START_MAIN_COL, main_sel);
        if (sub != START_SUB_NONE) {
            sub_h = start_sub_height(sub, doc_count);
            sub_row = START_MAIN_ROW + 1 + main_sel;
            if (sub_row + sub_h > VGA_HEIGHT) {
                sub_row = VGA_HEIGHT - sub_h;
            }
            if (sub_row < 0) {
                sub_row = 0;
            }
            if (sub_col + START_SUB_W > VGA_WIDTH) {
                sub_col = VGA_WIDTH - START_SUB_W;
            }
            start_draw_sub(sub_row, sub_col, sub, sub_sel, doc_count);
        }
        if (mouse_ready()) {
            mouse_render();
        }

        c = keyboard_getchar();

        if (c == KEY_MOUSE_CLICK) {
            int cr = 0, cc = 0;
            if (!mouse_consume_click(&cr, &cc)) {
                continue;
            }
            if (cr >= START_MAIN_ROW && cr < START_MAIN_ROW + START_MAIN_H &&
                cc >= START_MAIN_COL && cc < START_MAIN_COL + START_MAIN_W) {
                int idx = cr - (START_MAIN_ROW + 1);
                if (idx >= 0 && idx < start_main_count() &&
                    !start_main_items[idx].sep) {
                    main_sel = idx;
                    if (start_main_items[idx].sub) {
                        if (sub != start_main_items[idx].sub) {
                            sub = start_main_items[idx].sub;
                            sub_sel = 0;
                        }
                    } else if (start_main_items[idx].action) {
                        return start_main_items[idx].action;
                    }
                }
                continue;
            }
            if (sub != START_SUB_NONE) {
                if (cr >= sub_row && cr < sub_row + sub_h &&
                    cc >= sub_col && cc < sub_col + START_SUB_W) {
                    int idx = cr - (sub_row + 1);
                    int n = start_sub_count(sub, doc_count);
                    if (idx >= 0 && idx < n) {
                        if (sub == START_SUB_DOCS) {
                            if (doc_count > 0) {
                                return START_FILE_BASE + idx;
                            }
                        } else {
                            int act = start_sub_choose(sub, idx);
                            if (act) {
                                return act;
                            }
                        }
                    }
                    continue;
                }
            }
            return 0;
        }
        if (c == KEY_MOUSE_RCLICK) {
            int cr = 0, cc = 0;
            mouse_consume_right_click(&cr, &cc);
            continue;
        }
        if (c == KEY_ESC) {
            if (sub != START_SUB_NONE) {
                sub = START_SUB_NONE;
                sub_sel = 0;
                continue;
            }
            return 0;
        }
        if (sub == START_SUB_NONE) {
            if (c == KEY_UP || c == 'w' || c == 'W') {
                main_sel = start_next_main(main_sel, -1);
                continue;
            }
            if (c == KEY_DOWN || c == 's' || c == 'S') {
                main_sel = start_next_main(main_sel, 1);
                continue;
            }
            if (c == '\n' || c == '\r' || c == KEY_RIGHT) {
                if (start_main_items[main_sel].sub) {
                    sub = start_main_items[main_sel].sub;
                    sub_sel = 0;
                } else if (start_main_items[main_sel].action) {
                    return start_main_items[main_sel].action;
                }
                continue;
            }
        } else {
            int n = start_sub_count(sub, doc_count);
            if (c == KEY_LEFT) {
                sub = START_SUB_NONE;
                sub_sel = 0;
                continue;
            }
            if (n > 0 && (c == KEY_UP || c == 'w' || c == 'W')) {
                sub_sel = (sub_sel + n - 1) % n;
                continue;
            }
            if (n > 0 && (c == KEY_DOWN || c == 's' || c == 'S')) {
                sub_sel = (sub_sel + 1) % n;
                continue;
            }
            if (c == '\n' || c == '\r') {
                if (sub == START_SUB_DOCS) {
                    if (doc_count > 0) {
                        return START_FILE_BASE + sub_sel;
                    }
                } else {
                    int act = start_sub_choose(sub, sub_sel);
                    if (act) {
                        return act;
                    }
                }
                continue;
            }
        }
    }
}

/* ------------------------------------------------------------------ *
 * Icon dispatch and main loop
 * ------------------------------------------------------------------ */

static void desktop_launch(int id)
{
    switch (id) {
    case ICON_SHELL:
        vga_clear();
        shell_run_desktop();
        break;
    case ICON_FILES:
        desktop_enter_root();
        desktop_files();
        break;
    case ICON_NOTEPAD:
        desktop_notepad();
        break;
    case ICON_ABOUT:
        desktop_about();
        break;
    case ICON_LANG:
        lang_set(lang_get() == LANG_ZH ? LANG_EN : LANG_ZH);
        break;
    case ICON_POWER:
        screen_question("Shut down MiniOS?", "确认关机？", 1);
        break;
    case ICON_REBOOT:
        screen_question("Reboot the computer?", "确认重启？", 0);
        break;
    case ICON_HELP:
        desktop_help();
        break;
    case ICON_C:
        desktop_c_editor();
        break;
    case ICON_PY:
        desktop_python_editor();
        break;
    case ICON_EDITOR:
        desktop_text_editor();
        break;
    case ICON_HELLO:
        desktop_run_app_icon("HELLO.BIN", 0, 0);
        break;
    case ICON_INFO:
        desktop_run_app_icon("INFO.BIN", 0, 0);
        break;
    case ICON_GFX:
        desktop_run_app_icon("GFX.BIN", 0, 0);
        break;
    case ICON_SOUND: {
        const char *argv[1];
        argv[0] = "STAR.TON";
        desktop_run_app_icon("SOUND.BIN", 1, argv);
        break;
    }
    case ICON_CONV:
        desktop_run_app_icon("CONV.BIN", 0, 0);
        break;
    case ICON_CHAT:
        chat_run();
        break;
    case ICON_DISK:
        vga_clear();
        diskman_run();
        desktop_enter_root();
        break;
    case ICON_UPD_AUTO:
        /* toggle boot-time auto update check (persisted in C:\UPDATE.CFG) */
        update_auto_set(!update_auto_enabled());
        break;
    case ICON_UPD_NOW:
        vga_clear();
        vga_writeln(tr("MiniOS update - checking GitHub for a newer kernel...",
                       "MiniOS 更新 - 正在检查 GitHub 上有没有新内核……"));
        vga_writeln("");
        (void)update_run("", 1);
        vga_writeln("");
        vga_writeln(tr("Press any key to return to desktop.",
                       "按任意键返回桌面。"));
        wait_any_key();
        desktop_enter_root();
        break;
    default:
        break;
    }
}

void desktop_run(void)
{
    for (;;) {
        int c;
        int action = 0;
        int entry_index = -1;

        if (mouse_ready()) {
            mouse_erase();
        }
        desktop_draw();
        if (mouse_ready()) {
            mouse_enable_pointer();
        }

        c = keyboard_getchar();

        if (c == KEY_MOUSE_CLICK) {
            int row = 0, col = 0;
            if (mouse_consume_click(&row, &col)) {
                if (row >= 22 && row <= 24 && col >= 0 && col < 12) {
                    int start_action = desktop_start_menu();
                    if (start_action != 0) {
                        if (mouse_ready()) {
                            mouse_disable_pointer();
                        }
                        if (start_action >= START_FILE_BASE) {
                            int idx = start_action - START_FILE_BASE;
                            if (idx >= 0 && idx < desk_count) {
                                DesktopEntry selected = desk_entries[idx];
                                desktop_open_entry(&selected);
                            }
                        } else {
                            desktop_launch(start_action);
                        }
                    }
                    continue;
                }
                for (int i = 0; i < icon_count(); i++) {
                    int ir, ic;
                    desktop_icon_slot(i, &ir, &ic);
                    if (row >= ir && row < ir + ICON_CELL_H &&
                        col >= ic && col < ic + ICON_CELL_W) {
                        action = desktop_icons[i].id;
                        break;
                    }
                }
                if (action == 0) {
                    for (int i = 0; i < desk_count; i++) {
                        int ir, ic;
                        desktop_icon_slot(icon_count() + i, &ir, &ic);
                        if (row >= ir && row < ir + ICON_CELL_H &&
                            col >= ic && col < ic + ICON_CELL_W) {
                            entry_index = i;
                            break;
                        }
                    }
                }
            }
        } else if (c == KEY_MOUSE_RCLICK) {
            int row = 0, col = 0;
            if (mouse_consume_right_click(&row, &col)) {
                int hit_index = -1;
                for (int i = 0; i < desk_count; i++) {
                    int ir, ic;
                    desktop_icon_slot(icon_count() + i, &ir, &ic);
                    if (row >= ir && row < ir + ICON_CELL_H &&
                        col >= ic && col < ic + ICON_CELL_W) {
                        hit_index = i;
                        break;
                    }
                }
                if (hit_index >= 0) {
                    DesktopEntry selected = desk_entries[hit_index];
                    int is_dir = (selected.attr & FAT_ATTR_DIRECTORY) != 0;

                    if (is_dir || !ext_is(selected.name, ".BIN")) {
                        if (mouse_ready()) {
                            mouse_disable_pointer();
                        }
                        desktop_rename_entry(&selected);
                        continue;
                    }
                }
                {
                    int menu_action = desktop_context_menu(row, col);
                    if (menu_action != MENU_CANCEL) {
                        if (mouse_ready()) {
                            mouse_disable_pointer();
                        }
                        desktop_do_menu_action(menu_action);
                    }
                }
            }
            continue;
        } else if (c >= '1' && c <= '8') {
            action = c - '1' + 1;
        } else if (c == 'c' || c == 'C') {
            action = ICON_CHAT;
        }

        if (action == 0 && entry_index < 0) {
            continue;
        }
        if (mouse_ready()) {
            mouse_disable_pointer();
        }
        if (action != 0) {
            desktop_launch(action);
        } else {
            DesktopEntry selected = desk_entries[entry_index];
            desktop_open_entry(&selected);
        }
    }
}