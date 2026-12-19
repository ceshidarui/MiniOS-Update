#include "shell.h"
#include "vga.h"
#include "keyboard.h"
#include "fat12.h"
#include "string.h"
#include "system.h"
#include "editor.h"
#include "net.h"
#include "nic.h"
#include "update.h"
#include "cc.h"
#include "lang.h"
#include "ime.h"
#include "dl.h"
#include "gfx.h"
#include "app.h"
#include "doubao.h"
#include "diskmgr.h"
#include "chat.h"

static char line_buffer[256];
static char file_buffer[6144];

/* Exit status of the last command: 0 = success, non-zero = failure.
   Drives &&, ||, if errorlevel and %ERRORLEVEL%. */
static int shell_status;
static void shell_fail(void) { shell_status = 1; }

/* Defined further down but needed by the filters above them. */
static int equals_ci(const char *a, const char *b);
static int starts_with_ci(const char *line, const char *command);
static int char_lower(int value);
static void bat_unquote(char *s);
static void bat_int_str(int value, char *out, size_t out_size);
static int bat_take_quoted(const char **p, char quote, char *out,
                           size_t out_size);

/* Output of the left-hand side of a pipe, handed to filters on the right. */
static char bat_cap_buf[4096];
static const char *bat_pipe_in;
static uint32_t bat_pipe_len;

static void print_uint(uint32_t value)
{
    char digits[16];
    int count = 0;

    if (value == 0) {
        vga_putc('0');
        return;
    }

    while (value > 0) {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    }

    while (count > 0) {
        vga_putc(digits[--count]);
    }
}

static int shell_desktop_mode;
static int shell_leave_requested;

static void print_prompt(void)
{
    int drive = fat_current_drive();
    vga_write(drive == 0 ? "C:" : (drive == 1 ? "D:" : "?:"));
    vga_write(fat_current_path());
    vga_write("> ");
}

/*
 * Parse the first argument after the command name.  The command name is
 * skipped as a whole token so callers do not have to match its exact case
 * (DEL / del / Del all work).  "command" is kept for source compatibility
 * but is no longer used to compute the offset.
 */
static void parse_argument(const char *line, const char *command,
                           char *output, size_t output_size)
{
    const char *pointer = line;
    size_t length = 0;

    (void)command;

    while (*pointer != '\0' && *pointer != ' ' && *pointer != '\t') {
        pointer++;
    }
    while (*pointer == ' ' || *pointer == '\t') {
        pointer++;
    }

    while (*pointer != '\0' && *pointer != ' ' && *pointer != '\t' &&
           length + 1 < output_size) {
        output[length++] = *pointer++;
    }
    output[length] = '\0';
}

/* Copy the first whitespace-delimited token of a line. */
static void parse_first_token(const char *line, char *output, size_t output_size)
{
    const char *pointer = line;
    size_t length = 0;

    while (*pointer == ' ' || *pointer == '\t') {
        pointer++;
    }
    while (*pointer != '\0' && *pointer != ' ' && *pointer != '\t' &&
           length + 1 < output_size) {
        output[length++] = *pointer++;
    }
    output[length] = '\0';
}

static int dir_callback(const FatDirEntry *entry, uint32_t index, void *context)
{
    char display_name[13];
    int length = 0;

    (void)index;
    (void)context;

    if ((uint8_t)entry->name[0] == 0x00 ||
        (uint8_t)entry->name[0] == 0xE5) {
        return 0;
    }
    if (entry->attributes & FAT_ATTR_VOLUME_ID) {
        return 0;
    }

    for (int i = 0; i < 8; i++) {
        if (entry->name[i] != ' ') {
            display_name[length++] = entry->name[i];
        }
    }

    if (entry->extension[0] != ' ') {
        display_name[length++] = '.';
        for (int i = 0; i < 3; i++) {
            if (entry->extension[i] != ' ') {
                display_name[length++] = entry->extension[i];
            }
        }
    }
    display_name[length] = '\0';

    if (entry->attributes & FAT_ATTR_DIRECTORY) {
        vga_write("<DIR> ");
    } else {
        vga_write("      ");
    }

    vga_write(display_name);

    if ((entry->attributes & FAT_ATTR_DIRECTORY) == 0) {
        vga_write("  ");
        print_uint(entry->file_size);
        vga_write(tr(" bytes", " 字节"));
    }

    vga_putc('\n');
    return 0;
}

static void command_help(void)
{
    vga_writeln(tr("MiniOS shell commands:",
                   "MiniOS 命令列表："));
    vga_writeln(tr("  C: / D:             switch current FAT drive",
                   "  C: / D:             切换当前 FAT 盘符"));
    vga_writeln(tr("  disk [C|D MB]       show/adjust C: and D: partition sizes",
                   "  disk [C|D MB]       查看/调整 C 盘和 D 盘分区大小"));
    vga_writeln(tr("  cd <dir>            enter directory; cd .. returns",
                   "  cd <目录>           进入目录；cd .. 返回上级"));
    vga_writeln(tr("  dir                 list current directory",
                   "  dir                 列出当前目录"));
    vga_writeln(tr("  read/type <file>    print a text file",
                   "  read/type <文件>    显示文本文件内容"));
    vga_writeln(tr("  write <file> <text> create or overwrite a text file",
                   "  write <文件> <内容> 新建或覆盖文本文件"));
    vga_writeln(tr("  del/erase <file>   delete a file",
                   "  del/erase <文件>   删除文件"));
    vga_writeln(tr("  mkdir/md <dir>     create a directory",
                   "  mkdir/md <目录>    新建文件夹"));
    vga_writeln(tr("  rd/rmdir <dir>     remove an empty directory",
                   "  rd/rmdir <目录>    删除空文件夹"));
    vga_writeln(tr("  echo <text> [> file] print or create file; >> appends",
                   "  echo <内容> [> 文件] 显示或新建文件；>> 追加"));
    vga_writeln(tr("  copy con <file>     type lines, Ctrl+Z finishes",
                   "  copy con <文件>     逐行输入，Ctrl+Z 结束"));
    vga_writeln(tr("  edit <file>         DOS-style text editor",
                   "  edit <文件>         DOS 风格文本编辑器"));
    vga_writeln(tr("  run/batch <file> [args]  run a .bat script (or type its name)",
                   "  run/batch <文件> [参数]  运行 .bat 脚本（也可直接输文件名）"));
    vga_writeln(tr("  BAT: :label/goto, set %VAR%, if exist/defined/errorlevel/==,",
                   "  BAT：标签/goto、set %变量%、if exist/defined/errorlevel/=="));
    vga_writeln(tr("  BAT: for %%i in (...) / /l / /d / /f / /r, call, exit /b, shift",
                   "  BAT：for 列表/通配、/l 数字、/d 目录、/f 读文件或命令输出、/r 递归"));
    vga_writeln(tr("  BAT: %1..%9, %*, %~dp0 %~nx0, %CD%, %RANDOM%, %ERRORLEVEL%",
                   "  BAT：%1..%9、%*、%~dp0 %~nx0、%CD%、%RANDOM%、%ERRORLEVEL%"));
    vga_writeln(tr("  BAT: cmd && cmd, cmd || cmd, cmd & cmd, cmd | cmd, ( ... ) blocks",
                   "  BAT：cmd && cmd、cmd || cmd、cmd & cmd、cmd | cmd、括号块"));
    vga_writeln(tr("  BAT: set /a arithmetic, set /p input, !VAR! delayed expansion",
                   "  BAT：set /a 算术、set /p 输入、!变量! 延迟展开"));
    vga_writeln(tr("  find/findstr/sort/more [file]   filters, also read a pipe",
                   "  find/findstr/sort/more [文件]  过滤器，也可接管道输入"));
    vga_writeln(tr("  pause              wait for Enter (used inside scripts)",
                   "  pause              等待回车（脚本中使用）"));
    vga_writeln(tr("  cls                 clear screen",
                   "  cls                 清屏"));
    vga_writeln(tr("  ver                 show MiniOS version",
                   "  ver                 显示 MiniOS 版本"));
    vga_writeln(tr("  lang [zh|en]        switch interface language",
                   "  lang [zh|en]        切换中英文界面"));
    vga_writeln(tr("  pinyin [on|off]     Pinyin IME (Ctrl+Space toggles)",
                   "  pinyin [on|off]     拼音输入法（Ctrl+Space 切换）"));
    vga_writeln(tr("  trap                trigger IDT vector 0x80 for testing",
                   "  trap                触发 0x80 中断（测试用）"));
    vga_writeln(tr("  dhcp                obtain an IP address via DHCP",
                   "  dhcp                通过 DHCP 获取 IP 地址"));
    vga_writeln(tr("  netinfo             show NIC, IP, gateway, DNS and ARP",
                   "  netinfo             显示网卡、IP、网关、DNS、ARP"));
    vga_writeln(tr("  nicstats            dump Tx/Rx frame counters and CSR5",
                   "  nicstats            显示收发帧数与 CSR5 状态"));
    vga_writeln(tr("  chat                open LAN text chat (UDP 51515)",
                   "  chat                打开局域网文字聊天（UDP 51515）"));
    vga_writeln(tr("  ping <ip>           send ICMP echo to an IPv4 address",
                   "  ping <IP>           向 IPv4 地址发送 ICMP 探测"));
    vga_writeln(tr("  arp                 show the ARP cache",
                   "  arp                 显示 ARP 缓存"));
    vga_writeln(tr("  ren <old> <new>    rename a file or directory; ren X.TXT .BAK",
                   "  ren <旧名> <新名>  重命名文件或文件夹；ren X.TXT .BAK 只改后缀"));
    vga_writeln(tr("                     keeps the name and swaps the extension",
                   "                     保留主名，只替换扩展名"));
    vga_writeln(tr("  cc <file.c>        run C code (structs, enums, bitfields, funcptr, math)",
                   "  cc <文件.c>        运行 C 程序（结构体、枚举、位域、函数指针、数学库）"));
    vga_writeln(tr("  img <file.bmp>      show a 24/32-bit BMP via VBE",
                   "  img <文件.bmp>      用 VBE 显示 24/32 位 BMP 图片"));
    vga_writeln(tr("  app <file.bin>      load and run an external application",
                   "  app <文件.bin>      加载并运行外部应用程序"));
    vga_writeln(tr("  wget <url> [file]  download a link to the current disk",
                   "  wget <链接> [文件名] 把直链下载到当前磁盘"));
    vga_writeln(tr("                     e.g. wget https://host/a.bin D:\\SUB\\A.BIN",
                   "                     例：wget https://主机/a.bin D:\\目录\\A.BIN"));
    vga_writeln(tr("  update [h[:port]/p] check GitHub for a newer kernel",
                   "  update [主机[:端口]/路径] 检查 GitHub 上的新内核"));
    vga_writeln(tr("  ai key <sessionid>  store the doubao.com login cookie",
                   "  ai key <sessionid>  保存豆包网页登录 Cookie"));
    vga_writeln(tr("  ai <text>           chat with Doubao, reply prints here",
                   "  ai <文字>           和豆包聊天，回复直接打在屏幕上"));
    vga_writeln(tr("  ai end              drop the thread and delete it online",
                   "  ai end              结束上下文并从账号里删掉这条对话"));
    vga_writeln(tr("  ai ctx              show the current conversation",
                   "  ai ctx              查看当前会话状态"));
    vga_writeln(tr("  ai status | ai clear",
                   "  ai status | ai clear  查看／清除已保存的 Cookie"));
    vga_writeln(tr("  desktop             return to the graphical desktop",
                   "  desktop             返回桌面"));
    vga_writeln(tr("  exit                leave this shell and return to the desktop",
                   "  exit                退出这个 shell，返回桌面"));
    vga_writeln(tr("  shutdown            power off the computer (ACPI S5)",
                   "  shutdown            关机（ACPI S5）"));
}

static void command_read_named(const char *line, const char *command)
{
    char name[128];
    uint32_t bytes_read = 0;
    int result;

    parse_argument(line, command, name, sizeof(name));
    if (name[0] == '\0') {
        vga_write(tr("Usage: ", "用法："));
        vga_write(command);
        vga_writeln(tr(" <filename>", " <文件名>"));
        return;
    }

    result = fat_read_file(fat_current()->current_directory, name,
                           file_buffer, sizeof(file_buffer), &bytes_read);
    if (result != 0) {
        vga_write(command);
        vga_write(tr(": cannot read ", "：无法读取 "));
        vga_writeln(name);
        shell_fail();
        return;
    }

    if (bytes_read == 0) {
        vga_writeln(tr("(empty file)", "（空文件）"));
        return;
    }

    vga_write(file_buffer);
    if (file_buffer[bytes_read - 1] != '\n') {
        vga_putc('\n');
    }
}

static void command_read(const char *line)
{
    command_read_named(line, "read");
}

static void command_type(const char *line)
{
    command_read_named(line, "type");
}

static void command_write(const char *line)
{
    char name[128];
    const char *pointer = line + 5;
    size_t name_length = 0;

    while (*pointer == ' ' || *pointer == '\t') {
        pointer++;
    }

    while (*pointer != '\0' && *pointer != ' ' && *pointer != '\t' &&
           name_length + 1 < sizeof(name)) {
        name[name_length++] = *pointer++;
    }
    name[name_length] = '\0';

    while (*pointer == ' ' || *pointer == '\t') {
        pointer++;
    }

    if (name[0] == '\0') {
        vga_writeln(tr("Usage: write <filename> <text>",
                       "用法：write <文件名> <内容>"));
        return;
    }

    int result = fat_write_file(fat_current()->current_directory,
                                 name, pointer, (uint32_t)strlen(pointer));
    if (result != 0) {
        vga_write(tr("write: failed to write ", "write：写入失败 "));
        vga_writeln(name);
        shell_fail();
        return;
    }

    vga_write(tr("wrote ", "已写入 "));
    print_uint((uint32_t)strlen(pointer));
    vga_write(tr(" bytes to ", " 字节到 "));
    vga_writeln(name);
}

static void command_echo(const char *line)
{
    const char *pointer = line + 4;
    const char *redirect = 0;
    const char *text_start;
    const char *text_end;
    char text[256];
    char filename[128];
    int text_length = 0;
    int append = 0;
    int filename_length = 0;

    while (*pointer == ' ' || *pointer == '\t') {
        pointer++;
    }

    for (const char *scan = pointer; *scan != '\0'; scan++) {
        if (*scan == '>') {
            redirect = scan;
            break;
        }
    }

    text_start = pointer;
    text_end = redirect != 0 ? redirect : pointer + strlen(pointer);

    /* CMD's "echo." prints an empty line. */
    if (pointer[0] == '.' &&
        (pointer[1] == '\0' || pointer[1] == ' ' ||
         pointer[1] == '\t' || pointer[1] == '>')) {
        text_start = pointer + 1;
        if (redirect != 0 && redirect == pointer + 1) {
            text_end = text_start;
        }
    }

    while (text_start < text_end &&
           (*text_start == ' ' || *text_start == '\t')) {
        text_start++;
    }
    while (text_end > text_start &&
           (text_end[-1] == ' ' || text_end[-1] == '\t')) {
        text_end--;
    }

    text_length = (int)(text_end - text_start);
    if (text_length > (int)sizeof(text) - 1) {
        text_length = (int)sizeof(text) - 1;
    }
    memcpy(text, text_start, (size_t)text_length);
    text[text_length] = '\0';

    if (redirect == 0) {
        vga_writeln(text);
        return;
    }

    pointer = redirect + 1;
    if (*pointer == '>') {
        append = 1;
        pointer++;
    }
    while (*pointer == ' ' || *pointer == '\t') {
        pointer++;
    }

    while (*pointer != '\0' && *pointer != ' ' && *pointer != '\t' &&
           filename_length + 1 < (int)sizeof(filename)) {
        filename[filename_length++] = *pointer++;
    }
    filename[filename_length] = '\0';

    if (filename[0] == '\0') {
        vga_writeln(tr("Usage: echo <text> [> file | >> file]",
                       "用法：echo <内容> [> 文件 | >> 文件]"));
        return;
    }
    if (equals_ci(filename, "nul") || equals_ci(filename, "nul:")) {
        return;   /* echo x >nul : discard, like CMD */
    }

    if (!append) {
        char output[260];
        int output_length = 0;

        for (int i = 0; i < text_length && output_length < (int)sizeof(output) - 2; i++) {
            output[output_length++] = text[i];
        }
        output[output_length++] = '\n';

        if (fat_write_file(fat_current()->current_directory, filename,
                           output, (uint32_t)output_length) != 0) {
            vga_write(tr("echo: failed to write ", "echo：写入失败 "));
            vga_writeln(filename);
            shell_fail();
        return;
        }

        vga_write(tr("wrote ", "已写入 "));
        print_uint((uint32_t)output_length);
        vga_write(tr(" bytes to ", " 字节到 "));
        vga_writeln(filename);
        return;
    }

    uint32_t bytes_read = 0;
    uint32_t total = 0;

    if (fat_read_file(fat_current()->current_directory, filename,
                      file_buffer, sizeof(file_buffer), &bytes_read) != 0) {
        bytes_read = 0;
    }

    total = bytes_read;
    if (total > 0 && file_buffer[total - 1] != '\n' &&
        total < sizeof(file_buffer)) {
        file_buffer[total++] = '\n';
    }

    for (int i = 0; i < text_length && total < sizeof(file_buffer) - 1; i++) {
        file_buffer[total++] = text[i];
    }
    if (total < sizeof(file_buffer)) {
        file_buffer[total++] = '\n';
    }

    if (fat_write_file(fat_current()->current_directory, filename,
                       file_buffer, total) != 0) {
        vga_write(tr("echo: failed to append ", "echo：追加失败 "));
        vga_writeln(filename);
        shell_fail();
        return;
    }

    vga_write(tr("appended to ", "已追加到 "));
    vga_writeln(filename);
}

static void command_copy_con(const char *line)
{
    char first_token[32];
    char filename[128];
    const char *pointer;
    uint32_t total = 0;
    char input[256];

    parse_argument(line, "copy", first_token, sizeof(first_token));
    if (strcmp(first_token, "con") != 0) {
        vga_writeln(tr("Usage: copy con <filename>",
                       "用法：copy con <文件名>"));
        return;
    }

    pointer = line + 4;
    while (*pointer == ' ' || *pointer == '\t') {
        pointer++;
    }
    while (*pointer != '\0' && *pointer != ' ' && *pointer != '\t') {
        pointer++;
    }
    while (*pointer == ' ' || *pointer == '\t') {
        pointer++;
    }

    int filename_length = 0;
    while (*pointer != '\0' && *pointer != ' ' && *pointer != '\t' &&
           filename_length + 1 < (int)sizeof(filename)) {
        filename[filename_length++] = *pointer++;
    }
    filename[filename_length] = '\0';

    if (filename[0] == '\0') {
        vga_writeln(tr("Usage: copy con <filename>",
                       "用法：copy con <文件名>"));
        return;
    }

    vga_writeln(tr("Enter text lines. Press Ctrl+Z on an empty line to finish.",
                   "请逐行输入文本，在空行按 Ctrl+Z 结束。"));

    for (;;) {
        int status = keyboard_read_line_ex(input, sizeof(input));
        size_t length = strlen(input);

        if (status == KEY_LINE_CTRL_Z) {
            if (length > 0 && total + length + 1 <= sizeof(file_buffer)) {
                memcpy(file_buffer + total, input, length);
                total += (uint32_t)length;
                file_buffer[total++] = '\n';
            }
            vga_writeln("^Z");
            break;
        }

        if (total + length + 1 > sizeof(file_buffer)) {
            vga_writeln(tr("copy con: buffer full; file not saved.",
                           "copy con：缓冲区已满，文件未保存。"));
            return;
        }

        memcpy(file_buffer + total, input, length);
        total += (uint32_t)length;
        file_buffer[total++] = '\n';
    }

    if (fat_write_file(fat_current()->current_directory, filename,
                       file_buffer, total) != 0) {
        vga_write(tr("copy con: failed to write ", "copy con：写入失败 "));
        vga_writeln(filename);
        shell_fail();
        return;
    }

    vga_write(tr("wrote ", "已写入 "));
    print_uint(total);
    vga_write(tr(" bytes to ", " 字节到 "));
    vga_writeln(filename);
}

static void command_edit(const char *line)
{
    char name[128];

    parse_argument(line, "edit", name, sizeof(name));
    if (name[0] == '\0') {
        vga_writeln(tr("Usage: edit <filename>",
                       "用法：edit <文件名>"));
        return;
    }

    editor_run(name);
}

static void command_cd(const char *line)
{
    char argument[128];

    parse_argument(line, "cd", argument, sizeof(argument));
    if (argument[0] == '\0') {
        vga_write(tr("Current directory: ", "当前目录："));
        vga_writeln(fat_current_path());
        return;
    }

    int result = fat_change_directory(argument);
    if (result != 0) {
        vga_write(tr("cd: cannot enter ", "cd：无法进入 "));
        vga_writeln(argument);
    }
}

static int char_lower(int value)
{
    if (value >= 'A' && value <= 'Z') {
        return value + ('a' - 'A');
    }
    return value;
}

/* Case-insensitive prefix match; the command must end at a token boundary. */
static int starts_with_ci(const char *line, const char *command)
{
    size_t length = strlen(command);
    size_t i;

    for (i = 0; i < length; i++) {
        if (char_lower((unsigned char)line[i]) !=
            char_lower((unsigned char)command[i])) {
            return 0;
        }
    }
    return line[length] == '\0' || line[length] == ' ' ||
           line[length] == '\t';
}

static int equals_ci(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        if (char_lower((unsigned char)*a) !=
            char_lower((unsigned char)*b)) {
            return 0;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}


/* Holds a source file or a compiled MOSCCBIN image (~98 KB max). */
static char cc_source[48 * 1024];

/* copy the next blank separated token, advancing *cursor past it */
static int next_token(const char **cursor, char *output, size_t output_size)
{
    const char *pointer = *cursor;
    size_t length = 0;

    while (*pointer == ' ' || *pointer == '\t') {
        pointer++;
    }
    while (*pointer != '\0' && *pointer != ' ' && *pointer != '\t' &&
           length + 1 < output_size) {
        output[length++] = *pointer++;
    }
    output[length] = '\0';
    *cursor = pointer;
    return length > 0;
}

/*
 * ren <old> <new>
 * ren <old.ext> .newext   changes only the extension
 */
static void command_rename(const char *line)
{
    const char *cursor = line;
    char old_name[128];
    char new_name[128];
    char target[160];
    int result;

    while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') {
        cursor++;
    }
    if (!next_token(&cursor, old_name, sizeof(old_name)) ||
        !next_token(&cursor, new_name, sizeof(new_name))) {
        vga_writeln(tr("Usage: ren <old> <new>   or   ren <old.ext> .newext",
                       "用法：ren <旧名> <新名>   或   ren <旧名.后缀> .新后缀"));
        shell_fail();
        return;
    }

    if (new_name[0] == '.') {
        /* keep the base name, swap the extension */
        int dot = -1;
        int i = 0;

        while (old_name[i] != '\0') {
            if (old_name[i] == '.') {
                dot = i;
            }
            i++;
        }
        if (dot <= 0) {
            vga_writeln(tr("ren: the old name has no extension to replace.",
                           "ren：旧文件名没有可替换的后缀。"));
            return;
        }
        if (dot + 1 + (int)strlen(new_name) >= (int)sizeof(target)) {
            vga_writeln(tr("ren: new name too long.",
                           "ren：新名字太长。"));
            return;
        }
        for (i = 0; i < dot; i++) {
            target[i] = old_name[i];
        }
        strcpy(target + dot, new_name);
    } else {
        strcpy(target, new_name);
    }

    result = fat_rename(fat_current()->current_directory, old_name, target);
    if (result == 0) {
        vga_write(tr("Renamed ", "已重命名 "));
        vga_write(old_name);
        vga_write(tr(" -> ", " -> "));
        vga_writeln(target);
    } else if (result == -2) {
        vga_write(tr("ren: ", "ren："));
        vga_write(old_name);
        vga_writeln(tr(" not found.", " 未找到。"));
    } else if (result == -3) {
        vga_write(tr("ren: ", "ren："));
        vga_write(target);
        vga_writeln(tr(" already exists.", " 已存在。"));
    } else {
        vga_writeln(tr("ren: failed.", "ren：失败。"));
    }
}

static void command_cc(const char *line)
{
    char tokens[4][128];
    int ntok = 0;
    const char *q = line;
    uint32_t bytes_read = 0;
    int result;

    /* Tokenize: skip the command word "cc", then keep up to 4 tokens. */
    while (*q != '\0' && *q != ' ' && *q != '\t') {
        q++;
    }
    while (*q != '\0' && ntok < 4) {
        int k = 0;

        while (*q == ' ' || *q == '\t') {
            q++;
        }
        if (*q == '\0') {
            break;
        }
        while (*q != '\0' && *q != ' ' && *q != '\t' && k < 127) {
            tokens[ntok][k++] = *q++;
        }
        tokens[ntok][k] = '\0';
        ntok++;
    }

    if (ntok == 0) {
        vga_writeln(tr("Usage: cc <file.c>               run a C program",
                       "用法：cc <文件.c>（运行 C 程序）"));
        vga_writeln(tr("       cc -c <file.c> <out.bin>  compile to a .bin",
                       "       cc -c <文件.c> <输出.bin>（编译成字节码 bin）"));
        shell_fail();
        return;
    }

    /* cc -c src.c out.bin : compile only, do not run. */
    if (strcmp(tokens[0], "-c") == 0) {
        if (ntok < 3) {
            vga_writeln(tr("Usage: cc -c <file.c> <out.bin>",
                           "用法：cc -c <文件.c> <输出.bin>"));
            shell_fail();
            return;
        }
        result = fat_read_file(fat_current()->current_directory, tokens[1],
                               cc_source, sizeof(cc_source) - 1, &bytes_read);
        if (result != 0) {
            vga_write(tr("cc: cannot read ", "cc：无法读取 "));
            vga_writeln(tokens[1]);
            shell_fail();
            return;
        }
        if (bytes_read == 0) {
            vga_writeln(tr("cc: empty source file.", "cc：源文件为空。"));
            return;
        }
        cc_source[bytes_read] = '\0';
        cc_compile_source(cc_source, bytes_read,
                          (unsigned char *)cc_source,
                          (int)sizeof(cc_source), tokens[2]);
        return;
    }

    /* cc file.c (source) or cc file.bin (compiled bytecode image). */
    result = fat_read_file(fat_current()->current_directory, tokens[0],
                           cc_source, sizeof(cc_source) - 1, &bytes_read);
    if (result != 0) {
        vga_write(tr("cc: cannot read ", "cc：无法读取 "));
        vga_writeln(tokens[0]);
        shell_fail();
        return;
    }
    if (bytes_read == 0) {
        vga_writeln(tr("cc: empty file.", "cc：文件为空。"));
        return;
    }
    cc_source[bytes_read] = '\0';
    if (bytes_read >= 8 && memcmp(cc_source, CC_BIN_MAGIC, 8) == 0) {
        cc_run_snapshot((const unsigned char *)cc_source, bytes_read);
    } else {
        cc_run_pp(cc_source, bytes_read);
    }
}

static void command_app(const char *line)
{
    char name[128];
    char arg_store[6][96];
    const char *argv[6];
    int argc = 0;
    const char *p;
    int code;

    parse_argument(line, "app", name, sizeof(name));
    if (name[0] == '\0') {
        vga_writeln(tr("Usage: app <file.bin> [arg ...]  (run an external application)",
                       "用法：app <文件.bin> [参数 ...]（运行外部应用程序）"));
        shell_fail();
        return;
    }

    /* Skip the command word and the image name; the rest is argv. */
    p = line;
    while (*p != '\0' && *p != ' ' && *p != '\t') {
        p++;
    }
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    while (*p != '\0' && *p != ' ' && *p != '\t') {
        p++;
    }
    while (argc < 6) {
        size_t n = 0;

        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        while (*p != '\0' && *p != ' ' && *p != '\t' &&
               n + 1 < sizeof(arg_store[0])) {
            arg_store[argc][n++] = *p++;
        }
        while (*p != '\0' && *p != ' ' && *p != '\t') {
            p++;
        }
        arg_store[argc][n] = '\0';
        argv[argc] = arg_store[argc];
        argc++;
    }

    code = app_run_argv(name, argc, argv);
    if (code == -1) {
        vga_write(tr("app: cannot open ", "app：无法打开 "));
        vga_writeln(name);
        shell_fail();
    } else if (code == -2) {
        vga_writeln(tr("app: file too large (limit 256 KB).",
                       "app：文件太大（上限 256 KB）。"));
        shell_fail();
    } else if (code == -3) {
        vga_writeln(tr("app: read error.", "app：读取失败。"));
        shell_fail();
    } else if (code < 0) {
        vga_writeln(tr("app: load failed.", "app：加载失败。"));
        shell_fail();
    } else {
        if (code != 0) {
            vga_write(tr("app: exit code ", "app：退出码 "));
            print_uint((uint32_t)code);
            vga_writeln("");
            shell_fail();
        }
    }
}

static void command_delete(const char *line)
{
    char name[128];
    const char *command = starts_with_ci(line, "del") ? "del" : "erase";
    int result;

    parse_argument(line, command, name, sizeof(name));
    if (name[0] == '\0') {
        vga_write(tr("Usage: ", "用法："));
        vga_write(command);
        vga_writeln(tr(" <filename>", " <文件名>"));
        return;
    }

    result = fat_delete_file(fat_current()->current_directory, name);
    if (result == 0) {
        vga_write(tr("Deleted ", "已删除 "));
        vga_writeln(name);
    } else if (result == -3) {
        vga_write(command);
        vga_write(tr(": ", "："));
        vga_write(name);
        vga_writeln(tr(" is a directory; del only removes files.",
                       " 是文件夹；del 只能删除文件。"));
    } else {
        vga_write(command);
        vga_write(tr(": cannot delete ", "：无法删除 "));
        vga_writeln(name);
    }
}

static void command_mkdir(const char *line)
{
    char name[128];
    const char *command = starts_with_ci(line, "mkdir") ? "mkdir" : "md";
    int result;

    parse_argument(line, command, name, sizeof(name));
    if (name[0] == '\0') {
        vga_write(tr("Usage: ", "用法："));
        vga_write(command);
        vga_writeln(tr(" <directory>", " <目录名>"));
        shell_fail();
        return;
    }

    result = fat_make_directory(fat_current()->current_directory, name);
    if (result == 0) {
        vga_write(tr("Directory created: ", "文件夹已创建："));
        vga_writeln(name);
    } else if (result == -2) {
        vga_write(command);
        vga_write(tr(": ", "："));
        vga_write(name);
        vga_writeln(tr(" already exists.", " 已存在。"));
    } else {
        vga_write(command);
        vga_write(tr(": cannot create ", "：无法创建 "));
        vga_writeln(name);
    }
}

/*
 * wget / download <url> [destination]
 *
 * destination may carry a drive prefix and subdirectories (D:\SUB\NAME.BIN).
 * The downloader streams the body straight into the FAT12 file, so nothing is
 * buffered whole and a failed transfer removes the partial file again.
 */

/* Split "D:\SUB\NAME.EXT" into (drive, directory cluster, leaf name). */
static int wget_resolve(const char *spec, int *drive_out,
                        uint32_t *dir_out, char *leaf, size_t leaf_cap)
{
    const char *p = spec;
    uint32_t cluster = 0;
    int drive = -1;

    while (*p == ' ') {
        p++;
    }
    if (p[0] != '\0' && p[1] == ':' &&
        (p[0] == 'c' || p[0] == 'C' || p[0] == 'd' || p[0] == 'D')) {
        drive = (p[0] == 'c' || p[0] == 'C') ? 0 : 1;
        p += 2;
    }
    while (*p == '\\' || *p == '/') {
        p++;
    }

    for (;;) {
        char part[32];
        size_t n = 0;
        int is_last;

        while (*p != '\0' && *p != '\\' && *p != '/') {
            if (n + 1 < sizeof(part)) {
                part[n++] = *p;
            }
            p++;
        }
        part[n] = '\0';
        is_last = (*p == '\0');

        if (is_last) {
            if (part[0] == '\0') {
                return -1;
            }
            strncpy(leaf, part, leaf_cap - 1);
            leaf[leaf_cap - 1] = '\0';
            *drive_out = drive;
            *dir_out = cluster;
            return 0;
        }

        while (*p == '\\' || *p == '/') {
            p++;
        }
        if (part[0] != '\0') {
            FatDirEntry entry;
            uint32_t index;

            if (fat_find_entry(cluster, part, &entry, &index) != 0 ||
                (entry.attributes & FAT_ATTR_DIRECTORY) == 0) {
                return -1;
            }
            cluster = entry.cluster_low;
        }
    }
}

static void shell_print_num(uint32_t value)
{
    char tmp[12];
    int n = 0;

    if (value == 0) {
        vga_write("0");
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
        vga_write(one);
    }
}

/*
 * ai <text>          send a message to the Doubao web app
 * ai key <session>   store the sessionid cookie in C:\AI.CFG
 * ai status          report whether a cookie is stored
 * ai clear           forget the cookie
 */
static void command_ai(const char *line)
{
    const char *cursor = line;
    char word[16];

    if (!next_token(&cursor, word, sizeof(word))) {
        return;
    }
    while (*cursor == ' ' || *cursor == '\t') {
        cursor++;
    }

    if (*cursor == '\0') {
        vga_writeln(tr("Usage: ai <text>        chat with Doubao",
                       "用法：ai <文字>        和豆包聊天"));
        vga_writeln(tr("       ai key <sessionid>  save the web login cookie",
                       "       ai key <sessionid>  保存网页登录 Cookie"));
        vga_writeln(tr("       ai end | ai ctx     close / inspect the context",
                       "       ai end | ai ctx     结束上下文／查看当前会话"));
        vga_writeln(tr("       ai status | ai clear",
                       "       ai status | ai clear  查看／清除 Cookie"));
        vga_writeln(tr("The cookie comes from the browser: doubao.com > F12 >",
                       "Cookie 从浏览器里拿：打开 doubao.com > F12 >"));
        vga_writeln(tr("Application > Cookies > copy the sessionid value.",
                       "Application > Cookies > 复制 sessionid 的值。"));
        return;
    }

    {
        const char *save = cursor;

        if (next_token(&cursor, word, sizeof(word))) {
            while (*cursor == ' ' || *cursor == '\t') {
                cursor++;
            }

            if (equals_ci(word, "key")) {
                if (*cursor == '\0') {
                    vga_writeln(tr("ai: give the sessionid value.",
                                   "ai：请给出 sessionid 的值。"));
                    shell_fail();
                    return;
                }
                if (doubao_set_key(cursor) == 0) {
                    vga_writeln(tr("ai: sessionid saved to AI.CFG.",
                                   "ai：sessionid 已保存到 AI.CFG。"));
                } else {
                    vga_writeln(tr("ai: cannot write AI.CFG (disk full?)",
                                   "ai：写入 AI.CFG 失败（磁盘满了？）"));
                    shell_fail();
                }
                return;
            }
            if (equals_ci(word, "status")) {
                if (doubao_key_status()) {
                    vga_writeln(tr("ai: a sessionid is stored.",
                                   "ai：已保存 sessionid。"));
                } else {
                    vga_writeln(tr("ai: no sessionid stored yet.",
                                   "ai：还没有保存 sessionid。"));
                }
                return;
            }
            if (equals_ci(word, "end") || equals_ci(word, "close")) {
                if (doubao_end(*cursor && starts_with_ci(cursor, "force")) != 0) {
                    shell_fail();
                }
                return;
            }
            if (equals_ci(word, "ctx") || equals_ci(word, "context")) {
                doubao_ctx();
                return;
            }
            if (equals_ci(word, "selftest")) {
                if (doubao_selftest() != 0) {
                    shell_fail();
                }
                return;
            }
            if (equals_ci(word, "clear")) {
                doubao_clear_key();
                vga_writeln(tr("ai: AI.CFG removed.", "ai：AI.CFG 已删除。"));
                return;
            }
        }
        cursor = save;
    }

    if (doubao_chat(cursor) != 0) {
        shell_fail();
    }
}

static void command_wget(const char *line)
{
    const char *cursor = line;
    char keyword[16];
    char url[320];
    char dest[160];
    char leaf[32];
    int saved_drive;
    int drive = -1;
    uint32_t dir = 0;
    uint32_t bytes = 0;
    int rc;

    if (!next_token(&cursor, keyword, sizeof(keyword))) {
        return;
    }
    url[0] = '\0';
    dest[0] = '\0';
    if (next_token(&cursor, url, sizeof(url))) {
        bat_unquote(url);
    }
    if (next_token(&cursor, dest, sizeof(dest))) {
        bat_unquote(dest);
    }

    if (url[0] == '\0') {
        vga_writeln(tr("Usage: wget <url> [file]",
                       "用法：wget <链接> [保存文件名]"));
        shell_fail();
        return;
    }

    /* No destination given: take the last path segment of the URL. */
    if (dest[0] == '\0') {
        const char *slash = strrchr(url, '/');
        const char *pick = slash != 0 ? slash + 1 : url;
        size_t n = 0;

        while (pick[n] != '\0' && pick[n] != '?' && n + 1 < sizeof(leaf)) {
            leaf[n] = pick[n];
            n++;
        }
        leaf[n] = '\0';
        if (n == 0) {
            strcpy(leaf, "DOWNLOAD.BIN");
        }
    }

    saved_drive = fat_current_drive();

    if (dest[0] != '\0') {
        /* Resolve on the drive named in the destination, if any. */
        const char *probe = dest;

        while (*probe == ' ') {
            probe++;
        }
        if (probe[0] != '\0' && probe[1] == ':' &&
            (probe[0] == 'c' || probe[0] == 'C' ||
             probe[0] == 'd' || probe[0] == 'D')) {
            int want = (probe[0] == 'c' || probe[0] == 'C') ? 0 : 1;

            if (fat_select(want) != 0) {
                vga_writeln(tr("wget: that drive is not mounted.",
                               "wget：该盘未挂载。"));
                shell_fail();
                return;
            }
        }
        if (wget_resolve(dest, &drive, &dir, leaf, sizeof(leaf)) != 0) {
            vga_writeln(tr("wget: destination path not found.",
                           "wget：目标路径不存在。"));
            if (fat_current_drive() != saved_drive) {
                fat_select(saved_drive);
            }
            shell_fail();
            return;
        }
    } else {
        dir = fat_current()->current_directory;
    }

    {
        char where[96];
        uint32_t n2 = 0;
        int has_drive = 0;
        const char *dq = dest;

        while (*dq == ' ') {
            dq++;
        }
        if (dest[0] != '\0') {
            if (dq[0] != '\0' && dq[1] == ':' &&
                (dq[0] == 'c' || dq[0] == 'C' ||
                 dq[0] == 'd' || dq[0] == 'D')) {
                has_drive = 1;
            }
            if (!has_drive) {
                where[n2++] = (fat_current_drive() == 0) ? 'C' : 'D';
                where[n2++] = ':';
                if (dq[0] != '\\' && dq[0] != '/') {
                    where[n2++] = '\\';
                }
            }
            while (*dq && n2 + 2 < sizeof(where)) {
                char ch = *dq++;

                if (ch == '/') {
                    ch = '\\';
                }
                where[n2++] = ch;
            }
        } else {
            const char *pp = fat_current_path();

            where[n2++] = (fat_current_drive() == 0) ? 'C' : 'D';
            where[n2++] = ':';
            while (*pp && n2 + 2 < sizeof(where)) {
                where[n2++] = (*pp == '/') ? '\\' : *pp;
                pp++;
            }
            if (n2 > 0 && where[n2 - 1] != '\\') {
                where[n2++] = '\\';
            }
            {
                const char *lf = leaf;

                while (*lf && n2 + 1 < sizeof(where)) {
                    where[n2++] = *lf++;
                }
            }
        }
        where[n2] = '\0';
        vga_write(tr("wget: saving to ", "wget：保存到 "));
        vga_writeln(where);
    }

    rc = dl_fetch_to(dir, leaf, url, &bytes);

    if (fat_current_drive() != saved_drive) {
        fat_select(saved_drive);
    }

    if (rc != 0) {
        shell_fail();
        return;
    }

    vga_write(tr("wget: done, ", "wget：完成，"));
    shell_print_num(bytes);
    vga_writeln(tr(" bytes written.", " 字节已写入。"));
}

static void execute_command(const char *line);

static void command_rmdir(const char *line)
{
    char name[128];
    const char *command = starts_with_ci(line, "rmdir") ? "rmdir" : "rd";
    int result;

    parse_argument(line, command, name, sizeof(name));
    if (name[0] == '\0') {
        vga_write(tr("Usage: ", "用法："));
        vga_write(command);
        vga_writeln(tr(" <directory>", " <目录名>"));
        shell_fail();
        return;
    }

    result = fat_remove_directory(fat_current()->current_directory, name);
    if (result == 0) {
        vga_write(tr("Directory removed: ", "文件夹已删除："));
        vga_writeln(name);
    } else if (result == -2) {
        vga_write(command);
        vga_write(tr(": ", "："));
        vga_write(name);
        vga_writeln(tr(" is a file, not a directory.", " 是文件，不是文件夹。"));
    } else if (result == -3) {
        vga_write(command);
        vga_write(tr(": ", "："));
        vga_write(name);
        vga_writeln(tr(" is not empty.", " 非空，无法删除。"));
    } else if (result == -4) {
        vga_write(command);
        vga_writeln(tr(": cannot remove . , .. or the root directory.",
                       "：不能删除 .、.. 或根目录。"));
    } else if (result == -5) {
        vga_write(command);
        vga_write(tr(": ", "："));
        vga_write(name);
        vga_writeln(tr(" is the current directory; change out of it first.",
                       " 是当前目录，请先退出该目录。"));
    } else {
        vga_write(command);
        vga_write(tr(": cannot remove ", "：无法删除 "));
        vga_writeln(name);
    }
}

/*
 * Windows-style batch (.BAT) interpreter.
 *
 * Scripts are plain ASCII text files read from the current FAT12 directory.
 * Each line is expanded (%VAR%, %0..%9, %*, %%i) and then executed through
 * the same dispatcher as interactive input, so every shell command works
 * inside a script.  On top of that we implement the common CMD subset:
 *
 *   :label / goto label / goto :eof     labels and jumps
 *   set VAR=value / set VAR=            variables (shared across call)
 *   %VAR% %CD% %RANDOM% %0..%9 %*       expansion
 *   if [not] exist|defined|a==b cmd     single-line conditionals
 *   for %%i in (a b c) do cmd           list loop
 *   for %%f in (*.txt) do cmd           wildcard file loop
 *   call script.bat [args]              nested script with parameters
 *   exit /b                             end current script only
 *   shift                               shift %1..%9
 *   REM / :: comments, @echo off/on, pause, echo.
 *
 * v2.2 adds the rest of the common surface: && || & chains, | pipes (with
 * find/findstr/sort/more), ( ) multi-line blocks, if ... else, for /f /r,
 * set /a, set /p, !VAR! delayed expansion and %~dp0-style path modifiers.
 *
 * Still out of reach: calling real Win32 programs (no PE loader) and cmd's
 * built-in environment-inheritance semantics for child processes.
 */

#define BAT_MAX_DEPTH   3
#define BAT_MAX_LINES   384
#define BAT_MAX_LABELS  24
#define BAT_MAX_VARS    24
#define BAT_VAR_NAME    16
#define BAT_VAR_VALUE   96
#define BAT_MAX_ARGS    10
#define BAT_LINE_MAX    256
#define BAT_EXPAND_MAX  512
#define BAT_BUF_SIZE    4096
#define BAT_GLOB_MAX    48

typedef struct {
    char name[BAT_VAR_NAME];
    char value[BAT_VAR_VALUE];
    int used;
} BatVar;

typedef struct {
    char name[BAT_VAR_NAME + 4];
    uint16_t line;
    int used;
} BatLabel;

typedef struct {
    char *buf;
    uint16_t line_off[BAT_MAX_LINES];
    uint16_t nlines;
    BatLabel labels[BAT_MAX_LABELS];
    char args[BAT_MAX_ARGS][BAT_VAR_VALUE];
    int nargs;
    int echo_on;
    int pc;
    int exit_req;
    int exit_code;  /* explicit "exit /b N" code, -1 when unset */
    int goto_req;
    int active;
} BatFrame;

static char bat_buffers[BAT_MAX_DEPTH][BAT_BUF_SIZE];
static BatFrame bat_stack[BAT_MAX_DEPTH];
static int bat_depth = 0;
static BatVar bat_vars[BAT_MAX_VARS];
static BatFrame *bat_cur = 0;
static char bat_empty_args[1][BAT_VAR_VALUE];
static char (*bat_args)[BAT_VAR_VALUE] = bat_empty_args;
static int bat_nargs = 0;
static unsigned int bat_rand_state = 0x12345678u;
static int bat_errorlevel = 0; /* set by "exit /b N", read by %ERRORLEVEL% */

static int bat_exec_line(char *line);
static void bat_run_seq(char *s);
static char *bat_match_paren(char *s);
static int bat_run_script(const char *filename, char **argv, int argc);

static char *bat_trim(char *s)
{
    char *start = s;
    char *end;

    while (*start == ' ' || *start == '\t' ||
           *start == '\r' || *start == '\n') {
        start++;
    }
    end = start + strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' ||
                           end[-1] == '\r' || end[-1] == '\n')) {
        *--end = '\0';
    }
    return start;
}

typedef struct {
    char *o;
    char *end;
} BatOut;

static void bat_emit_char(BatOut *out, char c)
{
    if (out->o < out->end) {
        *out->o++ = c;
    }
}

static void bat_emit(BatOut *out, const char *s)
{
    if (s == 0) {
        s = "";
    }
    while (*s != '\0' && out->o < out->end) {
        *out->o++ = *s++;
    }
}

static BatVar *bat_var_find(const char *name)
{
    int i;

    for (i = 0; i < BAT_MAX_VARS; i++) {
        if (bat_vars[i].used && equals_ci(bat_vars[i].name, name)) {
            return &bat_vars[i];
        }
    }
    return 0;
}

static void bat_var_set(const char *name, const char *value)
{
    BatVar *v = bat_var_find(name);
    int i;

    if (v == 0) {
        for (i = 0; i < BAT_MAX_VARS; i++) {
            if (!bat_vars[i].used) {
                v = &bat_vars[i];
                break;
            }
        }
    }
    if (v == 0) {
        vga_writeln(tr("bat: too many variables.",
                       "批处理：变量数量已满。"));
        shell_fail();
        shell_fail();
        return;
    }
    v->used = 1;
    strncpy(v->name, name, BAT_VAR_NAME - 1);
    v->name[BAT_VAR_NAME - 1] = '\0';
    strncpy(v->value, value, BAT_VAR_VALUE - 1);
    v->value[BAT_VAR_VALUE - 1] = '\0';
}

static void bat_var_unset(const char *name)
{
    BatVar *v = bat_var_find(name);

    if (v != 0) {
        v->used = 0;
        v->name[0] = '\0';
        v->value[0] = '\0';
    }
}

static void bat_int_str(int value, char *out, size_t out_size)
{
    char tmp[12];
    int n = 0;
    int i;

    if (out_size == 0) {
        return;
    }
    if (value == 0) {
        out[0] = '0';
        out[1] = '\0';
        return;
    }
    while (value > 0 && n < 11) {
        tmp[n++] = (char)('0' + value % 10);
        value /= 10;
    }
    i = 0;
    while (n > 0 && i + 1 < (int)out_size) {
        out[i++] = tmp[--n];
    }
    out[i] = '\0';
}

/* Minimal signed decimal parser (freestanding C has no atoi). */
static int bat_atoi(const char *s)
{
    int sign = 1;
    int value = 0;

    while (*s == ' ' || *s == '\t') {
        s++;
    }
    if (*s == '-') {
        sign = -1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    while (*s >= '0' && *s <= '9') {
        value = value * 10 + (*s - '0');
        s++;
    }
    return sign * value;
}

/* Case-insensitive glob: '*' matches any run, '?' matches one char. */
static int bat_wildcard_match(const char *pattern, const char *str)
{
    const char *p = pattern;
    const char *s = str;
    const char *star_p = 0;
    const char *star_s = 0;

    while (*s != '\0') {
        if (*p == '?' ||
            char_lower((unsigned char)*p) == char_lower((unsigned char)*s)) {
            p++;
            s++;
        } else if (*p == '*') {
            star_p = p++;
            star_s = s;
        } else if (star_p != 0) {
            p = star_p + 1;
            s = ++star_s;
        } else {
            return 0;
        }
    }
    while (*p == '*') {
        p++;
    }
    return *p == '\0';
}

static void bat_entry_name(const FatDirEntry *entry, char *out, size_t out_size)
{
    int n = 0;
    int i;

    for (i = 0; i < 8; i++) {
        if (entry->name[i] != ' ' && n + 1 < (int)out_size) {
            out[n++] = entry->name[i];
        }
    }
    if (entry->extension[0] != ' ') {
        if (n + 1 < (int)out_size) {
            out[n++] = '.';
        }
        for (i = 0; i < 3; i++) {
            if (entry->extension[i] != ' ' && n + 1 < (int)out_size) {
                out[n++] = entry->extension[i];
            }
        }
    }
    out[n] = '\0';
}

/*
 * Expand %VAR%, %0..%9, %*, %%i (for variable) and the built-ins %CD% and
 * %RANDOM%.  Unclosed %NAME and stray '%' are left verbatim.  When for_var
 * is non-zero, a bare %i / %%i matching it is replaced by for_value.
 */
/*
 * for-loop variables.  "for %%i in (a b)" only needs one, but "for /f
 * tokens=1,2" hands out several at once, so the loop body expands against this
 * small table before falling back to the single-variable arguments.
 */
static void bat_unquote(char *s);
static void bat_do_setlocal(const char *line);
static void bat_do_endlocal(void);

static char bat_for_names[10];
static char bat_for_vals[10][BAT_VAR_VALUE];
static int bat_for_count;

/* Set by SETLOCAL EnableDelayedExpansion; makes !VAR! expand. */
static int bat_delayed;
static int bat_guard_forvars;

static const char *bat_for_lookup(char c)
{
    int i;

    for (i = 0; i < bat_for_count; i++) {
        if (bat_for_names[i] == c) {
            return bat_for_vals[i];
        }
    }
    return 0;
}

static void bat_for_clear(void)
{
    bat_for_count = 0;
}

static void bat_for_set(char c, const char *value)
{
    int i;

    c = (char)char_lower((unsigned char)c);
    for (i = 0; i < bat_for_count; i++) {
        if (bat_for_names[i] == c) {
            strncpy(bat_for_vals[i], value, BAT_VAR_VALUE - 1);
            bat_for_vals[i][BAT_VAR_VALUE - 1] = '\0';
            return;
        }
    }
    if (bat_for_count < 10) {
        bat_for_names[bat_for_count] = c;
        strncpy(bat_for_vals[bat_for_count], value, BAT_VAR_VALUE - 1);
        bat_for_vals[bat_for_count][BAT_VAR_VALUE - 1] = '\0';
        bat_for_count++;
    }
}

static void bat_do_setlocal(const char *line)
{
    const char *cursor = line;
    char tok[64];

    while (next_token(&cursor, tok, sizeof(tok))) {
        if (equals_ci(tok, "EnableDelayedExpansion")) {
            bat_delayed = 1;
        } else if (equals_ci(tok, "DisableDelayedExpansion")) {
            bat_delayed = 0;
        }
    }
}

static void bat_do_endlocal(void)
{
    bat_delayed = 0;
}

/*
 * %~ modifiers: d drive, p path, n name, x extension, f full path, s short.
 * Applied left to right, exactly like CMD (%~dpn0 = drive + path + name).
 */
static void bat_path_mods(const char *value, const char *mods,
                          char *out, size_t out_size)
{
    char buf[BAT_VAR_VALUE];
    char drive[4];
    char path[BAT_VAR_VALUE];
    char name[BAT_VAR_VALUE];
    char ext[BAT_VAR_VALUE];
    char full[BAT_VAR_VALUE * 2];
    const char *last_sep;
    const char *dot;
    size_t used = 0;
    size_t i;

    buf[0] = '\0';
    strncpy(buf, value, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    bat_unquote(buf);

    drive[0] = '\0';
    path[0] = '\0';
    name[0] = '\0';
    ext[0] = '\0';

    /* Split "C:\DIR\NAME.EXT" into its four pieces. */
    {
        const char *base = buf;
        const char *sep;

        if (buf[0] != '\0' && buf[1] == ':') {
            drive[0] = buf[0];
            drive[1] = ':';
            drive[2] = '\0';
            base = buf + 2;
        }
        last_sep = 0;
        for (sep = base; *sep != '\0'; sep++) {
            if (*sep == '\\' || *sep == '/') {
                last_sep = sep;
            }
        }
        if (last_sep != 0) {
            size_t n = (size_t)(last_sep - base) + 1;
            if (n >= sizeof(path)) {
                n = sizeof(path) - 1;
            }
            memcpy(path, base, n);
            path[n] = '\0';
            base = last_sep + 1;
        }
        dot = 0;
        for (sep = base; *sep != '\0'; sep++) {
            if (*sep == '.') {
                dot = sep;
            }
        }
        if (dot != 0 && dot != base) {
            size_t n = (size_t)(dot - base);
            if (n >= sizeof(name)) {
                n = sizeof(name) - 1;
            }
            memcpy(name, base, n);
            name[n] = '\0';
            strncpy(ext, dot, sizeof(ext) - 1);
            ext[sizeof(ext) - 1] = '\0';
        } else {
            strncpy(name, base, sizeof(name) - 1);
            name[sizeof(name) - 1] = '\0';
        }
    }

    /* A relative %0 (e.g. "v22.bat") still has a drive and directory in
     * CMD: they are the current ones. */
    if (drive[0] == '\0') {
        drive[0] = (fat_current_drive() == 0) ? 'C' : 'D';
        drive[1] = ':';
        drive[2] = '\0';
    }
    if (path[0] == '\0') {
        const char *dir = fat_current_path();
        size_t n = 0;
        while (dir[n] != '\0' && n + 1 < sizeof(path)) {
            path[n] = (dir[n] == '/') ? '\\' : dir[n];
            n++;
        }
        path[n] = '\0';
        if (n == 0 || path[n - 1] != '\\') {
            if (n + 1 < sizeof(path)) {
                path[n++] = '\\';
                path[n] = '\0';
            }
        }
    }

    /* %~f and %~s need an absolute-ish path, so rebuild it. */
    full[0] = '\0';
    strncat(full, drive[0] != '\0' ? drive : "C:", sizeof(full) - strlen(full) - 1);
    if (path[0] != '\0') {
        strncat(full, path, sizeof(full) - strlen(full) - 1);
    } else {
        strncat(full, "\\", sizeof(full) - strlen(full) - 1);
    }
    strncat(full, name, sizeof(full) - strlen(full) - 1);
    strncat(full, ext, sizeof(full) - strlen(full) - 1);

    if (out_size == 0) {
        return;
    }
    out[0] = '\0';

    if (mods[0] == '\0') {
        strncpy(out, buf, out_size - 1);   /* plain %~0: just strip quotes */
        out[out_size - 1] = '\0';
        return;
    }

    for (i = 0; mods[i] != '\0' && used + 1 < out_size; i++) {
        const char *piece = "";

        switch (mods[i]) {
        case 'd': piece = drive; break;
        case 'p': piece = path; break;
        case 'n': piece = name; break;
        case 'x': piece = ext; break;
        case 'f':
        case 's': piece = full; break;
        default: break;
        }
        while (*piece != '\0' && used + 1 < out_size) {
            out[used++] = *piece++;
        }
    }
    out[used] = '\0';
}

static void bat_expand(const char *src, char *dst, size_t dst_size,
                       char for_var, const char *for_value)
{
    BatOut out;
    const char *p = src;

    out.o = dst;
    out.end = dst + dst_size - 1;

    while (*p != '\0') {
        char nxt;

        /* Delayed expansion: !VAR! is resolved at execution time. */
        if (*p == '!' && bat_delayed) {
            const char *q = p + 1;
            char name[BAT_VAR_NAME];
            int len = 0;

            while (*q != '\0' && *q != '!' && len < BAT_VAR_NAME - 1) {
                name[len++] = *q++;
            }
            name[len] = '\0';
            if (*q == '!') {
                BatVar *v = bat_var_find(name);
                bat_emit(&out, v != 0 ? v->value : "");
                p = q + 1;
                continue;
            }
            bat_emit_char(&out, '!');
            p++;
            continue;
        }

        if (*p != '%') {
            bat_emit_char(&out, *p++);
            continue;
        }
        nxt = p[1];

        /* %~d0 / %~dpnx0 / %~nx1 ... */
        if (nxt == '~') {
            char mods[6];
            int mn = 0;
            const char *q = p + 2;

            while (*q != '\0' && mn < 5 &&
                   (*q == 'd' || *q == 'D' || *q == 'p' || *q == 'P' ||
                    *q == 'n' || *q == 'N' || *q == 'x' || *q == 'X' ||
                    *q == 'f' || *q == 'F' || *q == 's' || *q == 'S')) {
                mods[mn++] = (char)char_lower((unsigned char)*q);
                q++;
            }
            mods[mn] = '\0';

            if (*q == '\0') {
                bat_emit_char(&out, '%');
                p++;
                continue;
            }
            {
                char value[BAT_VAR_VALUE];
                char result[BAT_VAR_VALUE * 2];

                value[0] = '\0';
                if (*q >= '0' && *q <= '9') {
                    int idx = *q - '0';
                    if (idx < bat_nargs) {
                        strncpy(value, bat_args[idx], sizeof(value) - 1);
                        value[sizeof(value) - 1] = '\0';
                    }
                    q++;
                } else {
                    const char *fv = bat_for_lookup(
                        (char)char_lower((unsigned char)*q));
                    if (fv != 0) {
                        strncpy(value, fv, sizeof(value) - 1);
                        value[sizeof(value) - 1] = '\0';
                    } else if (for_var != 0 &&
                               char_lower((unsigned char)*q) ==
                                   char_lower((unsigned char)for_var)) {
                        strncpy(value, for_value, sizeof(value) - 1);
                        value[sizeof(value) - 1] = '\0';
                    }
                    q++;
                }
                bat_path_mods(value, mods, result, sizeof(result));
                bat_emit(&out, result);
                p = q;
                continue;
            }
        }

        if (nxt == '%') {
            char after = p[2];
            if (after != '\0' &&
                ((after >= 'a' && after <= 'z') ||
                 (after >= 'A' && after <= 'Z'))) {
                if (bat_guard_forvars) {
                    /* A for statement keeps %%~x for its own body: the same
                     * name may still hold last iteration's value. */
                    bat_emit_char(&out, '%');
                    bat_emit_char(&out, '%');
                    bat_emit_char(&out, after);
                    p += 3;
                    continue;
                }
                const char *fv = bat_for_lookup(
                    (char)char_lower((unsigned char)after));
                if (fv != 0) {
                    bat_emit(&out, fv);
                    p += 3;
                    continue;
                }
                if (for_var != 0 &&
                    char_lower((unsigned char)after) ==
                        char_lower((unsigned char)for_var)) {
                    bat_emit(&out, for_value);
                    p += 3;
                    continue;
                }
            }
            bat_emit_char(&out, '%');
            p += 2;
            continue;
        }

        if (nxt >= '0' && nxt <= '9') {
            int idx = nxt - '0';
            if (idx < bat_nargs) {
                bat_emit(&out, bat_args[idx]);
            }
            p += 2;
            continue;
        }

        if (nxt == '*') {
            int i;
            for (i = 1; i < bat_nargs; i++) {
                if (i > 1) {
                    bat_emit_char(&out, ' ');
                }
                bat_emit(&out, bat_args[i]);
            }
            p += 2;
            continue;
        }

        if ((nxt >= 'A' && nxt <= 'Z') ||
            (nxt >= 'a' && nxt <= 'z') || nxt == '_') {
            const char *name_start = p + 1;
            const char *q = name_start;
            char name[BAT_VAR_NAME];
            int len;

            while (*q != '\0' &&
                   ((*q >= 'A' && *q <= 'Z') ||
                    (*q >= 'a' && *q <= 'z') ||
                    (*q >= '0' && *q <= '9') || *q == '_')) {
                q++;
            }
            len = (int)(q - name_start);
            if (len >= BAT_VAR_NAME) {
                len = BAT_VAR_NAME - 1;
            }
            memcpy(name, name_start, (size_t)len);
            name[len] = '\0';

            /* Bare for-variable reference: %i (no closing %). */
            if (len == 1 && *q != '%') {
                const char *fv = bat_for_lookup(
                    (char)char_lower((unsigned char)name[0]));
                if (fv != 0) {
                    bat_emit(&out, fv);
                    p = q;
                    continue;
                }
                if (for_var != 0 &&
                    char_lower((unsigned char)name[0]) ==
                        char_lower((unsigned char)for_var)) {
                    bat_emit(&out, for_value);
                    p = q;
                    continue;
                }
            }

            if (*q == '%') {
                if (equals_ci(name, "CD")) {
                    bat_emit_char(&out,
                                  fat_current_drive() == 0 ? 'C' : 'D');
                    bat_emit_char(&out, ':');
                    bat_emit(&out, fat_current_path());
                } else if (equals_ci(name, "RANDOM")) {
                    char num[8];
                    bat_rand_state =
                        bat_rand_state * 1103515245u + 12345u;
                    bat_int_str((int)((bat_rand_state >> 16) & 0x7fff),
                                num, sizeof(num));
                    bat_emit(&out, num);
                } else if (equals_ci(name, "ERRORLEVEL")) {
                    char num[12];
                    bat_int_str(bat_errorlevel, num, sizeof(num));
                    bat_emit(&out, num);
                } else {
                    BatVar *v = bat_var_find(name);
                    bat_emit(&out, v != 0 ? v->value : "");
                }
                p = q + 1;
                continue;
            }
        }

        /* Stray '%' or unclosed reference: keep it verbatim. */
        bat_emit_char(&out, '%');
        p++;
    }

    *out.o = '\0';
}

static int bat_find_label(const char *name)
{
    int i;

    if (bat_cur == 0) {
        return -1;
    }
    while (*name == ':') {
        name++;
    }
    for (i = 0; i < BAT_MAX_LABELS; i++) {
        if (bat_cur->labels[i].used &&
            equals_ci(bat_cur->labels[i].name, name)) {
            return (int)bat_cur->labels[i].line;
        }
    }
    return -1;
}

static void bat_unquote(char *s)
{
    size_t n = strlen(s);
    size_t i;

    if (n >= 2 && s[0] == '"' && s[n - 1] == '"') {
        for (i = 0; i <= n - 2; i++) {
            s[i] = s[i + 1];
        }
        s[n - 2] = '\0';
    }
}

static void bat_do_goto(const char *line)
{
    const char *cursor = line;
    char label[BAT_VAR_NAME + 4];
    int n = 0;
    int target;

    while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') {
        cursor++;
    }
    while (*cursor == ' ' || *cursor == '\t') {
        cursor++;
    }
    while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t' &&
           n < (int)sizeof(label) - 1) {
        label[n++] = *cursor++;
    }
    label[n] = '\0';

    if (label[0] == '\0') {
        vga_writeln(tr("goto: missing label.", "goto：缺少标签名。"));
        if (bat_cur != 0) {
            bat_cur->exit_req = 1;
        }
        return;
    }
    if (equals_ci(label, ":eof") || equals_ci(label, "eof")) {
        if (bat_cur != 0) {
            bat_cur->exit_req = 1;
        }
        return;
    }

    target = bat_find_label(label);
    if (target < 0) {
        vga_write(tr("goto: label not found: ", "goto：找不到标签："));
        vga_writeln(label);
        if (bat_cur != 0) {
            bat_cur->exit_req = 1;
        }
        return;
    }
    if (bat_cur != 0) {
        bat_cur->goto_req = target;
    }
}

/*
 * set /a — integer expression evaluator.
 *   + - * / %   unary -   parentheses   decimal and 0x hex   variable names
 * CMD evaluates with 32-bit signed arithmetic; so do we.
 */
typedef struct {
    const char *p;
    int ok;
} BatExpr;

static void bat_expr_ws(BatExpr *e)
{
    while (*e->p == ' ' || *e->p == '\t') {
        e->p++;
    }
}

static int bat_expr_sum(BatExpr *e);

static int bat_expr_atom(BatExpr *e)
{
    bat_expr_ws(e);
    if (*e->p == '(') {
        int v;
        e->p++;
        v = bat_expr_sum(e);
        bat_expr_ws(e);
        if (*e->p == ')') {
            e->p++;
        } else {
            e->ok = 0;
        }
        return v;
    }
    if (*e->p == '0' && (e->p[1] == 'x' || e->p[1] == 'X')) {
        int v = 0;
        e->p += 2;
        while ((*e->p >= '0' && *e->p <= '9') ||
               (*e->p >= 'a' && *e->p <= 'f') ||
               (*e->p >= 'A' && *e->p <= 'F')) {
            int d;
            if (*e->p <= '9') {
                d = *e->p - '0';
            } else {
                d = char_lower((unsigned char)*e->p) - 'a' + 10;
            }
            v = v * 16 + d;
            e->p++;
        }
        return v;
    }
    if (*e->p >= '0' && *e->p <= '9') {
        int v = 0;
        while (*e->p >= '0' && *e->p <= '9') {
            v = v * 10 + (*e->p - '0');
            e->p++;
        }
        return v;
    }
    if ((*e->p >= 'A' && *e->p <= 'Z') ||
        (*e->p >= 'a' && *e->p <= 'z') || *e->p == '_') {
        char name[BAT_VAR_NAME];
        int n = 0;
        BatVar *v;

        while (*e->p != '\0' && n < BAT_VAR_NAME - 1 &&
               ((*e->p >= 'A' && *e->p <= 'Z') ||
                (*e->p >= 'a' && *e->p <= 'z') ||
                (*e->p >= '0' && *e->p <= '9') || *e->p == '_')) {
            name[n++] = *e->p++;
        }
        name[n] = '\0';
        v = bat_var_find(name);
        return v != 0 ? bat_atoi(v->value) : 0;
    }
    e->ok = 0;
    return 0;
}

static int bat_expr_unary(BatExpr *e)
{
    bat_expr_ws(e);
    if (*e->p == '-') {
        e->p++;
        return -bat_expr_unary(e);
    }
    if (*e->p == '+') {
        e->p++;
        return bat_expr_unary(e);
    }
    return bat_expr_atom(e);
}

static int bat_expr_mul(BatExpr *e)
{
    int v = bat_expr_unary(e);

    for (;;) {
        bat_expr_ws(e);
        if (*e->p == '*') {
            e->p++;
            v *= bat_expr_unary(e);
        } else if (*e->p == '/') {
            int d;
            e->p++;
            d = bat_expr_unary(e);
            if (d == 0) {
                vga_writeln(tr("set /a: division by zero.",
                               "set /a：除数为 0。"));
                e->ok = 0;
                return 0;
            }
            v /= d;
        } else if (*e->p == '%') {
            int d;
            e->p++;
            d = bat_expr_unary(e);
            if (d == 0) {
                vga_writeln(tr("set /a: division by zero.",
                               "set /a：除数为 0。"));
                e->ok = 0;
                return 0;
            }
            v %= d;
        } else {
            return v;
        }
    }
}

static int bat_expr_sum(BatExpr *e)
{
    int v = bat_expr_mul(e);

    for (;;) {
        bat_expr_ws(e);
        if (*e->p == '+') {
            e->p++;
            v += bat_expr_mul(e);
        } else if (*e->p == '-') {
            e->p++;
            v -= bat_expr_mul(e);
        } else {
            return v;
        }
    }
}

/* set /a NAME=expr [NAME2=expr ...] */
static void bat_do_seta(const char *rest)
{
    const char *cursor = rest;

    for (;;) {
        char name[BAT_VAR_NAME];
        char num[16];
        int n = 0;
        int value;
        BatExpr e;

        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        if (*cursor == '\0') {
            return;
        }
        while (*cursor != '\0' && *cursor != '=' &&
               *cursor != ' ' && *cursor != '\t' && n < BAT_VAR_NAME - 1) {
            name[n++] = *cursor++;
        }
        name[n] = '\0';
        while (*cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        if (*cursor != '=') {
            /* Bare expression: print the result like CMD does. */
            e.p = name;
            e.ok = 1;
            value = bat_expr_sum(&e);
            if (!e.ok) {
                vga_writeln(tr("set /a: bad expression.",
                               "set /a：表达式有误。"));
                shell_fail();
                return;
            }
            bat_int_str(value, num, sizeof(num));
            vga_writeln(num);
            return;
        }
        cursor++; /* skip '=' */
        e.p = cursor;
        e.ok = 1;
        value = bat_expr_sum(&e);
        if (!e.ok) {
            vga_write(tr("set /a: bad expression after ", "set /a：表达式有误："));
            vga_writeln(name);
            shell_fail();
            return;
        }
        bat_int_str(value, num, sizeof(num));
        bat_var_set(name, num);
        cursor = e.p;
        if (*cursor != ',' && *cursor != ';') {
            return;
        }
        cursor++;
    }
}

/* set /p NAME=prompt — reads one line from the keyboard. */
static void bat_do_setp(const char *rest)
{
    char prompt[BAT_VAR_VALUE];
    char value[BAT_VAR_VALUE];
    const char *cursor = rest;
    const char *eq;
    char name[BAT_VAR_NAME];
    int n;

    while (*cursor == ' ' || *cursor == '\t') {
        cursor++;
    }
    eq = cursor;
    while (*eq != '\0' && *eq != '=') {
        eq++;
    }
    if (*eq != '=') {
        vga_writeln(tr("set /p: expected NAME=prompt.",
                       "set /p：需要 变量=提示 的写法。"));
        shell_fail();
        return;
    }
    n = (int)(eq - cursor);
    if (n >= BAT_VAR_NAME) {
        n = BAT_VAR_NAME - 1;
    }
    memcpy(name, cursor, (size_t)n);
    name[n] = '\0';
    strncpy(prompt, eq + 1, sizeof(prompt) - 1);
    prompt[sizeof(prompt) - 1] = '\0';

    vga_write(prompt);
    keyboard_read_line(value, sizeof(value));
    bat_var_set(name, value);
}

static void bat_do_set(const char *line)
{
    const char *cursor = line;
    const char *eq;
    const char *q;
    const char *name_end;
    const char *val_start;
    const char *val_end;
    char name[BAT_VAR_NAME];
    char value[BAT_VAR_VALUE];
    int n;
    int vl;
    int i;

    while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') {
        cursor++;
    }
    while (*cursor == ' ' || *cursor == '\t') {
        cursor++;
    }

    if (*cursor == '\0') {
        for (i = 0; i < BAT_MAX_VARS; i++) {
            if (bat_vars[i].used) {
                vga_write(bat_vars[i].name);
                vga_putc('=');
                vga_writeln(bat_vars[i].value);
            }
        }
        return;
    }

    if (cursor[0] == '/' &&
        (cursor[1] == 'a' || cursor[1] == 'A')) {
        bat_do_seta(cursor + 2);
        return;
    }
    if (cursor[0] == '/' &&
        (cursor[1] == 'p' || cursor[1] == 'P')) {
        bat_do_setp(cursor + 2);
        return;
    }

    eq = 0;
    q = cursor;
    while (*q != '\0') {
        if (*q == '=') {
            eq = q;
            break;
        }
        q++;
    }

    if (eq == 0) {
        BatVar *v = bat_var_find(cursor);
        if (v != 0) {
            vga_write(v->name);
            vga_putc('=');
            vga_writeln(v->value);
        } else {
            vga_write(tr("Environment variable ", "环境变量 "));
            vga_write(cursor);
            vga_writeln(tr(" not defined.", " 未定义。"));
        }
        return;
    }

    name_end = eq;
    while (name_end > cursor &&
           (name_end[-1] == ' ' || name_end[-1] == '\t')) {
        name_end--;
    }
    n = (int)(name_end - cursor);
    if (n >= BAT_VAR_NAME) {
        n = BAT_VAR_NAME - 1;
    }
    memcpy(name, cursor, (size_t)n);
    name[n] = '\0';
    if (name[0] == '\0') {
        vga_writeln(tr("set: invalid variable name.",
                       "set：变量名无效。"));
        return;
    }

    val_start = eq + 1;
    val_end = val_start + strlen(val_start);
    while (val_end > val_start &&
           (val_end[-1] == ' ' || val_end[-1] == '\t')) {
        val_end--;
    }
    vl = (int)(val_end - val_start);
    if (vl >= BAT_VAR_VALUE) {
        vl = BAT_VAR_VALUE - 1;
    }
    memcpy(value, val_start, (size_t)vl);
    value[vl] = '\0';

    if (value[0] == '\0') {
        bat_var_unset(name);
    } else {
        bat_var_set(name, value);
    }
}

static void bat_do_exit(const char *line)
{
    const char *cursor = line + 4; /* skip "exit" */
    char tok[BAT_VAR_VALUE];

    /* "exit /b N" sets the script errorlevel; a bare "exit" leaves it. */
    while (next_token(&cursor, tok, sizeof(tok))) {
        if (equals_ci(tok, "/b")) {
            if (next_token(&cursor, tok, sizeof(tok))) {
                bat_errorlevel = bat_atoi(tok);
            }
            break;
        }
        if ((tok[0] >= '0' && tok[0] <= '9') || tok[0] == '-') {
            bat_errorlevel = bat_atoi(tok);
            break;
        }
    }

    if (bat_cur != 0) {
        bat_cur->exit_req = 1;
        bat_cur->exit_code = bat_errorlevel;
    }
}

static void bat_do_shift(void)
{
    int i;

    if (bat_cur == 0 || bat_cur->nargs <= 1) {
        return;
    }
    for (i = 1; i < bat_cur->nargs - 1; i++) {
        strncpy(bat_cur->args[i], bat_cur->args[i + 1],
                BAT_VAR_VALUE - 1);
        bat_cur->args[i][BAT_VAR_VALUE - 1] = '\0';
    }
    bat_cur->nargs--;
    bat_nargs = bat_cur->nargs;
}

typedef struct {
    const char *pattern;
    char names[BAT_GLOB_MAX][13];
    int count;
    int want_dir; /* 0 = files only, 1 = directories only (for /d) */
} BatGlob;

static int bat_glob_callback(const FatDirEntry *entry, uint32_t index,
                             void *context)
{
    BatGlob *glob = (BatGlob *)context;
    char name[13];
    int is_dir;

    (void)index;

    if ((uint8_t)entry->name[0] == 0x00 ||
        (uint8_t)entry->name[0] == 0xE5) {
        return 0;
    }
    if (entry->attributes & FAT_ATTR_VOLUME_ID) {
        return 0;
    }
    is_dir = (entry->attributes & FAT_ATTR_DIRECTORY) != 0;
    if (glob->want_dir) {
        if (!is_dir) {
            return 0;
        }
    } else if (is_dir) {
        return 0;
    }

    bat_entry_name(entry, name, sizeof(name));
    if (glob->count < BAT_GLOB_MAX &&
        bat_wildcard_match(glob->pattern, name)) {
        strncpy(glob->names[glob->count], name, 12);
        glob->names[glob->count][12] = '\0';
        glob->count++;
    }
    return 0;
}

/*
 * ---------------------------------------------------------------------------
 * for /f  and  for /r
 * ---------------------------------------------------------------------------
 */

/* Read a "quoted string" starting at *p; returns 0 when there is none. */
static int bat_take_quoted(const char **p, char quote, char *out, size_t out_size)
{
    const char *q = *p;
    size_t n = 0;

    while (*q == ' ' || *q == '\t') {
        q++;
    }
    if (*q != quote) {
        return 0;
    }
    q++;
    while (*q != '\0' && *q != quote && n + 1 < out_size) {
        out[n++] = *q++;
    }
    out[n] = '\0';
    if (*q == quote) {
        q++;
    }
    *p = q;
    return 1;
}

/* Copy the text between '(' at *p and its matching ')' (quotes respected). */
static int bat_take_group(const char **p, char *out, size_t out_size)
{
    const char *q = *p;
    size_t n = 0;
    int depth = 0;
    int quote = 0;

    while (*q == ' ' || *q == '\t') {
        q++;
    }
    if (*q != '(') {
        return 0;
    }
    while (*q != '\0') {
        if (quote) {
            if (*q == '"') {
                quote = 0;
            }
        } else if (*q == '"') {
            quote = 1;
        } else if (*q == '(') {
            depth++;
            if (depth == 1) {
                q++;
                continue;
            }
        } else if (*q == ')') {
            depth--;
            if (depth == 0) {
                out[n] = '\0';
                *p = q + 1;
                return 1;
            }
        }
        if (depth >= 1 && n + 1 < out_size) {
            out[n++] = *q;
        }
        q++;
    }
    return 0;
}

static char bat_forf_buf[2048];
static char bat_forf_line[512];

/* Run the loop body for one iteration of the for /f token set. */
static int bat_for_body(char first_var, const char **values, int count,
                        const char *cmd)
{
    char expanded[BAT_EXPAND_MAX];
    int i;

    bat_for_clear();
    for (i = 0; i < count; i++) {
        bat_for_set((char)(first_var + i), values[i]);
    }
    bat_expand(cmd, expanded, sizeof(expanded), 0, 0);
    bat_exec_line(expanded);
    if (bat_cur != 0 && (bat_cur->goto_req >= 0 || bat_cur->exit_req)) {
        return 1;
    }
    return 0;
}

static void bat_for_f(const char *line)
{
    char opts[96];
    char var[16];
    char source[BAT_VAR_VALUE * 4];
    char cmd[BAT_EXPAND_MAX];
    char delims[16];
    int tokens[9];
    int ntok = 1;
    int skip = 0;
    int usebackq = 0;
    char eol = ';';
    const char *p = line;
    char tok[32];
    char first_var;
    uint32_t bytes = 0;
    char *text;

    opts[0] = '\0';
    if (!next_token(&p, tok, sizeof(tok))) {          /* for */
        return;
    }
    if (!next_token(&p, tok, sizeof(tok))) {          /* /f */
        return;
    }
    if (!bat_take_quoted(&p, '"', opts, sizeof(opts))) {
        opts[0] = '\0';
    }
    if (!next_token(&p, var, sizeof(var))) {
        vga_writeln(tr("for /f: missing loop variable.",
                       "for /f：缺少循环变量。"));
        shell_fail();
        return;
    }
    {
        const char *vp = var;
        while (*vp == '%') {
            vp++;
        }
        if (*vp == '\0') {
            shell_fail();
            return;
        }
        first_var = (char)char_lower((unsigned char)*vp);
    }
    if (!next_token(&p, tok, sizeof(tok)) || !equals_ci(tok, "in")) {
        vga_writeln(tr("for /f: expected 'in (...)'.",
                       "for /f：需要 in (…)。"));
        shell_fail();
        return;
    }
    if (!bat_take_group(&p, source, sizeof(source))) {
        vga_writeln(tr("for /f: expected (source).",
                       "for /f：需要 (来源)。"));
        shell_fail();
        return;
    }
    if (!next_token(&p, tok, sizeof(tok)) || !equals_ci(tok, "do")) {
        vga_writeln(tr("for /f: expected 'do'.",
                       "for /f：缺少 do。"));
        shell_fail();
        return;
    }
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    strncpy(cmd, p, sizeof(cmd) - 1);
    cmd[sizeof(cmd) - 1] = '\0';
    if (cmd[0] == '\0') {
        return;
    }

    /* Defaults follow CMD: delims = space and tab, tokens = 1, eol = ';'. */
    strcpy(delims, " \t");
    tokens[0] = 1;
    {
        const char *o = opts;
        while (*o != '\0') {
            char key[16];
            char value[32];
            int kn = 0;
            int vn = 0;

            while (*o == ' ' || *o == '\t') {
                o++;
            }
            while (*o != '\0' && *o != '=' && *o != ' ' && *o != '\t' &&
                   kn < (int)sizeof(key) - 1) {
                key[kn++] = *o++;
            }
            key[kn] = '\0';
            if (*o == '=') {
                o++;
                while (*o != '\0' && *o != ' ' && *o != '\t' &&
                       vn < (int)sizeof(value) - 1) {
                    value[vn++] = *o++;
                }
            }
            value[vn] = '\0';
            if (key[0] == '\0') {
                break;
            }
            if (equals_ci(key, "delims")) {
                strncpy(delims, value, sizeof(delims) - 1);
                delims[sizeof(delims) - 1] = '\0';
            } else if (equals_ci(key, "tokens")) {
                const char *v = value;
                int n = 0;
                while (*v != '\0' && n < 9) {
                    int num = 0;
                    int got = 0;
                    while (*v == ' ' || *v == ',') {
                        v++;
                    }
                    while (*v >= '0' && *v <= '9') {
                        num = num * 10 + (*v - '0');
                        v++;
                        got = 1;
                    }
                    if (!got) {
                        break;
                    }
                    tokens[n++] = num;
                }
                if (n > 0) {
                    ntok = n;
                }
            } else if (equals_ci(key, "skip")) {
                skip = bat_atoi(value);
            } else if (equals_ci(key, "eol")) {
                eol = value[0];
            } else if (equals_ci(key, "usebackq")) {
                usebackq = 1;
            }
        }
    }

    /* Where does the text come from: a file, or the output of a command. */
    {
        const char *src = source;
        char quoted[BAT_VAR_VALUE * 4];

        while (*src == ' ' || *src == '\t') {
            src++;
        }
        if ((*src == '\'' && !usebackq) || *src == '`') {
            char q = *src;
            const char *end = src + strlen(src);
            size_t n;

            src++;
            while (end > src && (end[-1] == ' ' || end[-1] == '\t')) {
                end--;
            }
            if (end > src && end[-1] == q) {
                end--;
            }
            n = (size_t)(end - src);
            if (n >= sizeof(quoted)) {
                n = sizeof(quoted) - 1;
            }
            memcpy(quoted, src, n);
            quoted[n] = '\0';
            vga_capture_begin(bat_forf_buf, sizeof(bat_forf_buf) - 1);
            bat_run_seq(quoted);
            bytes = vga_capture_end();
            if (bytes >= sizeof(bat_forf_buf)) {
                bytes = sizeof(bat_forf_buf) - 1;
            }
            bat_forf_buf[bytes] = '\0';
        } else if (*src == '"' || (*src == '\'' && usebackq)) {
            const char *q = src;
            char open = *src;
            if (!bat_take_quoted(&q, open, quoted, sizeof(quoted))) {
                return;
            }
            if (usebackq && open == '"') {
                if (fat_read_file(fat_current()->current_directory, quoted,
                                  bat_forf_buf, sizeof(bat_forf_buf) - 1,
                                  &bytes) != 0) {
                    vga_write(tr("for /f: cannot open ", "for /f：无法打开 "));
                    vga_writeln(quoted);
                    shell_fail();
                    return;
                }
            } else {
                /* Plain "text" is a literal string to parse, as in CMD. */
                strncpy(bat_forf_buf, quoted, sizeof(bat_forf_buf) - 1);
                bat_forf_buf[sizeof(bat_forf_buf) - 1] = '\0';
                bytes = (uint32_t)strlen(bat_forf_buf);
            }
            bat_forf_buf[bytes] = '\0';
        } else {
            char name[BAT_VAR_VALUE];
            strncpy(name, src, sizeof(name) - 1);
            name[sizeof(name) - 1] = '\0';
            bat_trim(name);
            if (fat_read_file(fat_current()->current_directory, name,
                              bat_forf_buf, sizeof(bat_forf_buf) - 1,
                              &bytes) != 0) {
                vga_write(tr("for /f: cannot open ", "for /f：无法打开 "));
                vga_writeln(name);
                shell_fail();
                return;
            }
            bat_forf_buf[bytes] = '\0';
        }
    }

    text = bat_forf_buf;
    {
        int lineno = 0;

        while (*text != '\0') {
            char *e = text;
            char *fields[9];
            int nfields = 0;
            const char *values[9];
            char zero[1];
            int i;

            while (*e != '\0' && *e != '\n') {
                e++;
            }
            {
                size_t len = (size_t)(e - text);
                if (len >= sizeof(bat_forf_line)) {
                    len = sizeof(bat_forf_line) - 1;
                }
                memcpy(bat_forf_line, text, len);
                bat_forf_line[len] = '\0';
            }
            if (e != text && e[-1] == '\r') {
                bat_forf_line[strlen(bat_forf_line) - 1] = '\0';
            }
            text = (*e == '\n') ? e + 1 : e;

            if (lineno++ < skip) {
                continue;
            }
            if (bat_forf_line[0] == '\0') {
                continue;
            }
            if (eol != '\0' && bat_forf_line[0] == eol) {
                continue;
            }

            /* Split into fields.  An empty delims= keeps the whole line. */
            if (delims[0] == '\0') {
                fields[nfields++] = bat_forf_line;
            } else {
                char *q = bat_forf_line;
                while (*q != '\0' && nfields < 9) {
                    while (*q != '\0' && strchr(delims, *q) != 0) {
                        *q++ = '\0';
                    }
                    if (*q == '\0') {
                        break;
                    }
                    fields[nfields++] = q;
                    while (*q != '\0' && strchr(delims, *q) == 0) {
                        q++;
                    }
                }
            }
            if (nfields == 0) {
                continue;
            }
            zero[0] = '\0';
            for (i = 0; i < ntok; i++) {
                int idx = tokens[i] - 1;
                values[i] = (idx >= 0 && idx < nfields) ? fields[idx] : zero;
            }
            if (bat_for_body(first_var, values, ntok, cmd)) {
                return;
            }
        }
    }
}

/*
 * for /r — walk the current directory tree.  The FAT12 root lives in a fixed
 * area, so only real subdirectories are recursed into (depth limited to 3).
 */
#define BAT_WALK_MAX 40
#define BAT_PATH_MAX 64

typedef struct {
    char name[13];
    uint32_t cluster;
    int is_dir;
} BatWalkEntry;

typedef struct {
    BatWalkEntry *list;
    int cap;
    int count;
} BatWalkCtx;

static int bat_walk_cb(const FatDirEntry *entry, uint32_t index, void *context)
{
    BatWalkCtx *ctx = (BatWalkCtx *)context;
    uint8_t first = (uint8_t)entry->name[0];

    (void)index;

    if (first == 0x00 || first == 0xE5) {
        return 0;
    }
    if (first == '.') {
        return 0;
    }
    if (entry->attributes & FAT_ATTR_VOLUME_ID) {
        return 0;
    }
    if (ctx->count >= ctx->cap) {
        return 1;
    }
    bat_entry_name(entry, ctx->list[ctx->count].name, 13);
    ctx->list[ctx->count].cluster =
        (uint32_t)entry->cluster_low |
        ((uint32_t)entry->cluster_high << 16);
    ctx->list[ctx->count].is_dir =
        (entry->attributes & FAT_ATTR_DIRECTORY) != 0;
    ctx->count++;
    return 0;
}

static void bat_walk_dir(uint32_t cluster, const char *prefix,
                         const char *pattern, char paths[][BAT_PATH_MAX],
                         int *count, int depth)
{
    BatWalkEntry list[BAT_WALK_MAX];
    BatWalkCtx ctx;
    int i;

    ctx.list = list;
    ctx.cap = BAT_WALK_MAX;
    ctx.count = 0;
    fat_dir_foreach(cluster, bat_walk_cb, &ctx);

    for (i = 0; i < ctx.count; i++) {
        if (ctx.list[i].is_dir) {
            continue;
        }
        if (*count >= BAT_GLOB_MAX) {
            return;
        }
        if (!bat_wildcard_match(pattern, ctx.list[i].name)) {
            continue;
        }
        strncpy(paths[*count], prefix, BAT_PATH_MAX - 1);
        paths[*count][BAT_PATH_MAX - 1] = '\0';
        strncat(paths[*count], "\\",
                BAT_PATH_MAX - strlen(paths[*count]) - 1);
        strncat(paths[*count], ctx.list[i].name,
                BAT_PATH_MAX - strlen(paths[*count]) - 1);
        (*count)++;
    }

    if (depth >= 3) {
        return;
    }
    for (i = 0; i < ctx.count; i++) {
        char sub[BAT_PATH_MAX];
        if (!ctx.list[i].is_dir || ctx.list[i].cluster < 2) {
            continue;
        }
        strncpy(sub, prefix, sizeof(sub) - 1);
        sub[sizeof(sub) - 1] = '\0';
        strncat(sub, "\\", sizeof(sub) - strlen(sub) - 1);
        strncat(sub, ctx.list[i].name, sizeof(sub) - strlen(sub) - 1);
        bat_walk_dir(ctx.list[i].cluster, sub, pattern, paths, count,
                     depth + 1);
    }
}

static void bat_for_r(const char *line)
{
    char var[16];
    char set[BAT_VAR_VALUE * 2];
    char cmd[BAT_EXPAND_MAX];
    char prefix[BAT_PATH_MAX];
    static char paths[BAT_GLOB_MAX][BAT_PATH_MAX];
    int count = 0;
    const char *p = line;
    char tok[32];
    char first_var;
    const char *cp;
    int i;

    if (!next_token(&p, tok, sizeof(tok))) {          /* for */
        return;
    }
    if (!next_token(&p, tok, sizeof(tok))) {          /* /r */
        return;
    }
    if (!next_token(&p, var, sizeof(var))) {
        vga_writeln(tr("for /r: missing loop variable.",
                       "for /r：缺少循环变量。"));
        shell_fail();
        return;
    }
    if (var[0] != '%') {
        /* "for /r DIR %%i in" — DIR is accepted but the walk starts at the
           current directory, which is the only one we can resolve cheaply. */
        if (!next_token(&p, var, sizeof(var))) {
            shell_fail();
            return;
        }
    }
    {
        const char *vp = var;
        while (*vp == '%') {
            vp++;
        }
        if (*vp == '\0') {
            shell_fail();
            return;
        }
        first_var = (char)char_lower((unsigned char)*vp);
    }
    if (!next_token(&p, tok, sizeof(tok)) || !equals_ci(tok, "in")) {
        vga_writeln(tr("for /r: expected 'in (...)'.",
                       "for /r：需要 in (…)。"));
        shell_fail();
        return;
    }
    if (!bat_take_group(&p, set, sizeof(set))) {
        vga_writeln(tr("for /r: expected (pattern).",
                       "for /r：需要 (匹配式)。"));
        shell_fail();
        return;
    }
    if (!next_token(&p, tok, sizeof(tok)) || !equals_ci(tok, "do")) {
        vga_writeln(tr("for /r: expected 'do'.",
                       "for /r：缺少 do。"));
        shell_fail();
        return;
    }
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    strncpy(cmd, p, sizeof(cmd) - 1);
    cmd[sizeof(cmd) - 1] = '\0';
    if (cmd[0] == '\0') {
        return;
    }
    bat_trim(set);
    bat_unquote(set);

    /* Build the starting prefix: "C:" plus the current path with '\'. */
    prefix[0] = (fat_current_drive() == 0) ? 'C' : 'D';
    prefix[1] = ':';
    prefix[2] = '\0';
    cp = fat_current_path();
    while (*cp != '\0' &&
           strlen(prefix) + 1 < sizeof(prefix)) {
        char ch = (*cp == '/') ? '\\' : *cp;
        size_t len = strlen(prefix);
        prefix[len] = ch;
        prefix[len + 1] = '\0';
        cp++;
    }
    while (strlen(prefix) > 2 &&
           prefix[strlen(prefix) - 1] == '\\') {
        prefix[strlen(prefix) - 1] = '\0';
    }

    bat_walk_dir(fat_current()->current_directory, prefix, set,
                 paths, &count, 0);

    for (i = 0; i < count; i++) {
        const char *values[1];
        values[0] = paths[i];
        if (bat_for_body(first_var, values, 1, cmd)) {
            return;
        }
    }
}

static void bat_do_for(const char *line)
{
    char buf[BAT_EXPAND_MAX];
    char tok[BAT_VAR_VALUE];
    char list[BAT_EXPAND_MAX];
    const char *p = buf;
    const char *list_start;
    const char *list_end;
    const char *do_pos;
    const char *cmd;
    const char *lp;
    char item[BAT_VAR_VALUE];
    char for_var = 0;
    int mode = 0; /* 0=list/glob, 1=/l numeric, 2=/d directories */
    int i;

    strncpy(buf, line, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    if (!next_token(&p, tok, sizeof(tok))) {
        return; /* for */
    }
    if (!next_token(&p, tok, sizeof(tok))) {
        return; /* first candidate: switch or %%i */
    }

    /* Optional switch: /l, /d (and hand off to the /f and /r parsers). */
    while (tok[0] == '/') {
        if (equals_ci(tok, "/l")) {
            mode = 1;
        } else if (equals_ci(tok, "/d")) {
            mode = 2;
        } else if (equals_ci(tok, "/f")) {
            bat_for_f(line);
            return;
        } else if (equals_ci(tok, "/r")) {
            bat_for_r(line);
            return;
        } else {
            break; /* unknown switch: let it be parsed as the variable */
        }
        if (!next_token(&p, tok, sizeof(tok))) {
            return;
        }
    }

    {
        const char *vp = tok;
        while (*vp == '%') {
            vp++;
        }
        if (*vp != '\0') {
            for_var = (char)char_lower((unsigned char)*vp);
        }
    }
    if (for_var == 0) {
        vga_writeln(tr("for: missing loop variable.",
                       "for：缺少循环变量。"));
        return;
    }

    if (!next_token(&p, tok, sizeof(tok)) ||
        !equals_ci(tok, "in")) {
        vga_writeln(tr("for: expected 'in'.", "for：缺少 in。"));
        return;
    }

    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p != '(') {
        vga_writeln(tr("for: expected (list).", "for：需要 (列表)。"));
        return;
    }
    list_start = p + 1;
    list_end = 0;
    {
        const char *q = list_start;
        while (*q != '\0' && *q != ')') {
            q++;
        }
        if (*q != ')') {
            vga_writeln(tr("for: missing ')'.", "for：缺少右括号。"));
            return;
        }
        list_end = q;
    }

    {
        int len = (int)(list_end - list_start);
        if (len >= (int)sizeof(list)) {
            len = (int)sizeof(list) - 1;
        }
        memcpy(list, list_start, (size_t)len);
        list[len] = '\0';
    }

    do_pos = list_end + 1;
    while (*do_pos == ' ' || *do_pos == '\t') {
        do_pos++;
    }
    if (!starts_with_ci(do_pos, "do")) {
        vga_writeln(tr("for: expected 'do'.", "for：缺少 do。"));
        return;
    }
    cmd = do_pos + 2;
    while (*cmd == ' ' || *cmd == '\t') {
        cmd++;
    }
    if (*cmd == '\0') {
        return;
    }

    /* for /l %%i in (start,step,end) do ... */
    if (mode == 1) {
        char parts[3][BAT_VAR_VALUE];
        int pi = 0;
        const char *q = list;
        int start, step, end, cur;

        memset(parts, 0, sizeof(parts));
        while (*q != '\0' && pi < 3) {
            const char *a = q;
            while (*q != '\0' && *q != ',') {
                q++;
            }
            {
                int len = (int)(q - a);
                if (len >= BAT_VAR_VALUE) {
                    len = BAT_VAR_VALUE - 1;
                }
                memcpy(parts[pi], a, (size_t)len);
                parts[pi][len] = '\0';
            }
            pi++;
            if (*q == ',') {
                q++;
            }
        }
        if (pi < 3) {
            vga_writeln(tr("for /l: need (start,step,end).",
                           "for /l：需要 (起始,步长,结束)。"));
            return;
        }
        start = bat_atoi(parts[0]);
        step = bat_atoi(parts[1]);
        end = bat_atoi(parts[2]);
        if (step == 0) {
            vga_writeln(tr("for /l: step must not be zero.",
                           "for /l：步长不能为 0。"));
            return;
        }
        cur = start;
        for (;;) {
            char num[16];
            char expanded[BAT_EXPAND_MAX];
            if (step > 0) {
                if (cur > end) {
                    break;
                }
            } else {
                if (cur < end) {
                    break;
                }
            }
            bat_int_str(cur, num, sizeof(num));
            bat_expand(cmd, expanded, sizeof(expanded), for_var, num);
            bat_exec_line(expanded);
            if (bat_cur != 0 &&
                (bat_cur->goto_req >= 0 || bat_cur->exit_req)) {
                break;
            }
            cur += step;
        }
        return;
    }

    lp = list;
    while (next_token(&lp, item, sizeof(item))) {
        int is_glob = 0;
        const char *q = item;

        while (*q != '\0') {
            if (*q == '*' || *q == '?') {
                is_glob = 1;
                break;
            }
            q++;
        }

        if (is_glob) {
            BatGlob glob;
            glob.pattern = item;
            glob.count = 0;
            glob.want_dir = (mode == 2);
            fat_dir_foreach(fat_current()->current_directory,
                            bat_glob_callback, &glob);
            for (i = 0; i < glob.count; i++) {
                char expanded[BAT_EXPAND_MAX];
                bat_expand(cmd, expanded, sizeof(expanded),
                           for_var, glob.names[i]);
                bat_exec_line(expanded);
                if (bat_cur != 0 &&
                    (bat_cur->goto_req >= 0 || bat_cur->exit_req)) {
                    break;
                }
            }
        } else {
            char expanded[BAT_EXPAND_MAX];
            char literal[BAT_VAR_VALUE];

            /* for /d with a literal name: only iterate real directories. */
            if (mode == 2) {
                FatDirEntry de;
                strncpy(literal, item, sizeof(literal) - 1);
                literal[sizeof(literal) - 1] = '\0';
                bat_unquote(literal);
                if (fat_find_entry(fat_current()->current_directory,
                                   literal, &de, 0) != 0 ||
                    (de.attributes & FAT_ATTR_DIRECTORY) == 0) {
                    continue;
                }
            }
            bat_expand(cmd, expanded, sizeof(expanded), for_var, item);
            bat_exec_line(expanded);
            if (bat_cur != 0 &&
                (bat_cur->goto_req >= 0 || bat_cur->exit_req)) {
                break;
            }
        }
    }
}

static void bat_do_if(const char *line)
{
    char buf[BAT_EXPAND_MAX];
    char tok[BAT_VAR_VALUE];
    char left[BAT_VAR_VALUE];
    char right[BAT_VAR_VALUE];
    char file[BAT_VAR_VALUE];
    char var[BAT_VAR_VALUE];
    const char *p = buf;
    const char *cmd;
    int negate = 0;
    int result = 0;
    const char *eq2;
    const char *q;
    int ll;

    strncpy(buf, line, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    if (!next_token(&p, tok, sizeof(tok))) {
        return; /* if */
    }
    if (!next_token(&p, tok, sizeof(tok))) {
        return;
    }
    if (equals_ci(tok, "not")) {
        negate = 1;
        if (!next_token(&p, tok, sizeof(tok))) {
            return;
        }
    }

    if (equals_ci(tok, "exist")) {
        FatDirEntry entry;
        if (!next_token(&p, file, sizeof(file))) {
            return;
        }
        bat_unquote(file);
        cmd = p;
        result = (fat_find_entry(fat_current()->current_directory,
                                 file, &entry, 0) == 0);
    } else if (equals_ci(tok, "defined")) {
        if (!next_token(&p, var, sizeof(var))) {
            return;
        }
        cmd = p;
        result = (bat_var_find(var) != 0);
    } else if (equals_ci(tok, "errorlevel")) {
        if (!next_token(&p, var, sizeof(var))) {
            return;
        }
        cmd = p;
        /* CMD: "if errorlevel N" is true when errorlevel >= N. */
        result = (bat_errorlevel >= bat_atoi(var));
    } else {
        eq2 = 0;
        q = tok;
        while (*q != '\0') {
            if (q[0] == '=' && q[1] == '=') {
                eq2 = q;
                break;
            }
            q++;
        }
        if (eq2 == 0) {
            vga_writeln(tr("if: expected == comparison.",
                           "if：需要 == 比较。"));
            return;
        }
        ll = (int)(eq2 - tok);
        if (ll >= BAT_VAR_VALUE) {
            ll = BAT_VAR_VALUE - 1;
        }
        memcpy(left, tok, (size_t)ll);
        left[ll] = '\0';
        strncpy(right, eq2 + 2, BAT_VAR_VALUE - 1);
        right[BAT_VAR_VALUE - 1] = '\0';
        bat_unquote(left);
        bat_unquote(right);
        cmd = p;
        result = equals_ci(left, right);
    }

    if (negate) {
        result = !result;
    }

    while (*cmd == ' ' || *cmd == '\t') {
        cmd++;
    }
    {
        char then_buf[BAT_EXPAND_MAX];
        char else_buf[BAT_EXPAND_MAX];
        char *then_part = then_buf;
        char *else_part = 0;
        const char *c = cmd;

        then_buf[0] = '\0';
        else_buf[0] = '\0';

        if (*c == '(') {
            char *close = bat_match_paren((char *)c);
            size_t n;

            if (close == 0) {
                vga_writeln(tr("if: unbalanced ')' in block.",
                               "if：括号块没有配对。"));
                shell_fail();
                return;
            }
            n = (size_t)(close - c) - 1;
            if (n >= sizeof(then_buf)) {
                n = sizeof(then_buf) - 1;
            }
            memcpy(then_buf, c + 1, n);
            then_buf[n] = '\0';
            c = close + 1;
            while (*c == ' ' || *c == '\t') {
                c++;
            }
            if (starts_with_ci(c, "else") &&
                (c[4] == ' ' || c[4] == '\t' || c[4] == '\0' ||
                 c[4] == '(')) {
                c += 4;
                while (*c == ' ' || *c == '\t') {
                    c++;
                }
                if (*c == '(') {
                    char *close2 = bat_match_paren((char *)c);
                    size_t n2;
                    if (close2 == 0) {
                        shell_fail();
                        return;
                    }
                    n2 = (size_t)(close2 - c) - 1;
                    if (n2 >= sizeof(else_buf)) {
                        n2 = sizeof(else_buf) - 1;
                    }
                    memcpy(else_buf, c + 1, n2);
                    else_buf[n2] = '\0';
                } else {
                    strncpy(else_buf, c, sizeof(else_buf) - 1);
                    else_buf[sizeof(else_buf) - 1] = '\0';
                }
                else_part = else_buf;
            }
        } else {
            /* Single-line form: "if a==b cmd else cmd2". */
            const char *q = c;
            int quote2 = 0;
            const char *found = 0;

            while (*q != '\0') {
                if (*q == '"') {
                    quote2 = !quote2;
                } else if (!quote2 && q[0] == ' ' &&
                           starts_with_ci(q + 1, "else") &&
                           (q[5] == ' ' || q[5] == '\t')) {
                    found = q;
                    break;
                }
                q++;
            }
            if (found != 0) {
                size_t n = (size_t)(found - c);
                if (n >= sizeof(then_buf)) {
                    n = sizeof(then_buf) - 1;
                }
                memcpy(then_buf, c, n);
                then_buf[n] = '\0';
                q = found + 6;
                while (*q == ' ' || *q == '\t') {
                    q++;
                }
                strncpy(else_buf, q, sizeof(else_buf) - 1);
                else_buf[sizeof(else_buf) - 1] = '\0';
                else_part = else_buf;
            } else {
                strncpy(then_buf, c, sizeof(then_buf) - 1);
                then_buf[sizeof(then_buf) - 1] = '\0';
            }
        }

        then_part = bat_trim(then_buf);
        if (result) {
            if (*then_part != '\0') {
                bat_run_seq(then_part);
            }
        } else if (else_part != 0) {
            char *ep = bat_trim(else_part);
            if (*ep != '\0') {
                bat_run_seq(ep);
            }
        }
    }
}

/*
 * ---------------------------------------------------------------------------
 * Command chaining: &  &&  ||  |  and ( ... ) groups.
 *
 * Four precedence levels, lowest first:
 *
 *   0:  cmd & cmd            always run both
 *   1:  cmd && cmd / cmd || cmd   depend on the exit status of the left side
 *   2:  cmd | cmd            left side's output becomes the right side's input
 *   3:  ( group ) or a single command
 *
 * Levels 0/1/2 split on the first operator found outside quotes and outside
 * parentheses, then recurse, which keeps "a && b | c" -> a && (b | c).
 * ---------------------------------------------------------------------------
 */

static void bat_run_seq(char *s);
static void bat_exec_simple(char *cmd);

/* Pointer to the matching ')' for the '(' at s, or 0. */
static char *bat_match_paren(char *s)
{
    int depth = 0;
    int quote = 0;
    char *p;

    for (p = s; *p != '\0'; p++) {
        if (quote) {
            if (*p == '"') {
                quote = 0;
            }
            continue;
        }
        if (*p == '"') {
            quote = 1;
        } else if (*p == '(') {
            depth++;
        } else if (*p == ')') {
            depth--;
            if (depth == 0) {
                return p;
            }
        }
    }
    return 0;
}

/*
 * what: 0 = single '&' (not &&), 1 = "&&" or "||", 2 = single '|' (not ||).
 * Quotes and parentheses are respected so "echo a & b" and "( x & y )" work.
 */
static char *bat_scan_top(char *s, int what)
{
    int quote = 0;
    int depth = 0;
    char *p;

    for (p = s; *p != '\0'; p++) {
        if (quote) {
            if (*p == '"') {
                quote = 0;
            }
            continue;
        }
        if (*p == '"') {
            quote = 1;
            continue;
        }
        if (*p == '(') {
            depth++;
            continue;
        }
        if (*p == ')') {
            if (depth > 0) {
                depth--;
            }
            continue;
        }
        if (depth != 0) {
            continue;
        }
        if (what == 0) {
            if (*p == '\n') {
                return p;
            }
            if (*p == '&' && p[1] != '&' && !(p > s && p[-1] == '&')) {
                return p;
            }
        } else if (what == 1) {
            if ((p[0] == '&' && p[1] == '&') ||
                (p[0] == '|' && p[1] == '|')) {
                return p;
            }
        } else {
            if (p[0] == '|' && p[1] != '|') {
                return p;
            }
        }
    }
    return 0;
}

/* level 3: a parenthesised group, or one command. */
static void bat_run_atom(char *s)
{
    char *t = bat_trim(s);

    if (*t == '\0') {
        return;
    }
    if (*t == '(') {
        char *close = bat_match_paren(t);
        if (close != 0) {
            *close = '\0';
            bat_run_seq(t + 1);
        } else {
            vga_writeln(tr("bat: unbalanced ')' in a block.",
                           "批处理：括号块没有配对。"));
            shell_fail();
        }
        return;
    }
    bat_exec_simple(t);
}

/* level 2: pipeline. */
static void bat_run_pipe(char *s)
{
    char *bar = bat_scan_top(s, 2);
    uint32_t captured;

    if (bar == 0) {
        bat_run_atom(s);
        return;
    }
    *bar = '\0';
    vga_capture_begin(bat_cap_buf, sizeof(bat_cap_buf));
    bat_run_atom(s);
    captured = vga_capture_end();
    bat_pipe_in = bat_cap_buf;
    bat_pipe_len = captured;
    bat_run_pipe(bar + 1);
    bat_pipe_in = 0;
    bat_pipe_len = 0;
}

/* level 1: && and ||, evaluated strictly left to right.  A skipped segment
 * leaves the status alone, so "A && B || C" still reaches C when A fails. */
static void bat_run_cond(char *s)
{
    int status;
    int is_or;
    char *op = bat_scan_top(s, 1);

    if (op == 0) {
        bat_run_pipe(s);
        return;
    }
    *op = '\0';
    bat_run_pipe(s);
    status = shell_status;
    is_or = (op[0] == '|');
    s = op + 2;

    for (;;) {
        char *next = bat_scan_top(s, 1);
        int next_is_or = 0;

        if (next != 0) {
            next_is_or = (next[0] == '|');
            *next = '\0';
        }
        if (is_or ? (status != 0) : (status == 0)) {
            bat_run_pipe(s);
            status = shell_status;
        }
        if (next == 0) {
            break;
        }
        is_or = next_is_or;
        s = next + 2;
    }
}

/* level 0: & runs both sides unconditionally. */
static void bat_run_seq(char *s)
{
    for (;;) {
        char *amp = bat_scan_top(s, 0);

        if (amp == 0) {
            bat_run_cond(s);
            return;
        }
        *amp = '\0';
        bat_run_cond(s);
        s = amp + 1;
    }
}

static int bat_exec_line(char *line)
{
    if (line == 0) {
        return 0;
    }
    shell_status = 0;
    bat_run_seq(line);
    /* A successful command leaves %ERRORLEVEL% alone, so "call sub.bat" that
     * ends with "exit /b 7" keeps 7 readable on the next line.  A failure
     * always records its code. */
    if (shell_status != 0) {
        bat_errorlevel = shell_status;
    }
    return 0;
}

/* level 3 worker: dispatch one command that contains no operators. */
static void bat_exec_simple(char *cmd)
{
    char name[32];

    if (cmd == 0) {
        return;
    }
    cmd = bat_trim(cmd);
    if (*cmd == '\0') {
        return;
    }
    parse_first_token(cmd, name, sizeof(name));

    if (equals_ci(name, "goto")) {
        bat_do_goto(cmd);
    } else if (equals_ci(name, "setlocal")) {
        bat_do_setlocal(cmd);
    } else if (equals_ci(name, "endlocal")) {
        bat_do_endlocal();
    } else if (equals_ci(name, "set")) {
        bat_do_set(cmd);
    } else if (equals_ci(name, "if")) {
        bat_do_if(cmd);
    } else if (equals_ci(name, "for")) {
        bat_do_for(cmd);
    } else if (equals_ci(name, "exit")) {
        bat_do_exit(cmd);
    } else if (equals_ci(name, "shift")) {
        bat_do_shift();
    } else {
        /* call/run/batch/exec and every shell command go through dispatch. */
        execute_command(cmd);
    }
}

static int first_token_is_bat(const char *line)
{
    char token[128];
    size_t length;

    parse_first_token(line, token, sizeof(token));
    length = strlen(token);
    if (length < 4) {
        return 0;
    }
    return equals_ci(token + length - 4, ".bat");
}

static int is_echo_switch(const char *line, const char *state)
{
    char token[16];

    if (!starts_with_ci(line, "echo")) {
        return 0;
    }
    parse_argument(line, "echo", token, sizeof(token));
    return equals_ci(token, state);
}

static int bat_run_script(const char *filename, char **argv, int argc)
{
    BatFrame *frame;
    char path[128];
    uint32_t bytes_read = 0;
    int result;
    int i;
    int nlines = 0;
    char *p;

    if (bat_depth >= BAT_MAX_DEPTH) {
        vga_writeln(tr("run: too many nested scripts.",
                       "run：脚本嵌套层数过多。"));
        return -1;
    }

    frame = &bat_stack[bat_depth];
    frame->buf = bat_buffers[bat_depth];
    frame->nlines = 0;
    frame->echo_on = 1;
    frame->pc = 0;
    frame->exit_req = 0;
    frame->exit_code = -1;
    frame->goto_req = -1;
    frame->active = 1;
    frame->nargs = 0;
    for (i = 0; i < BAT_MAX_LABELS; i++) {
        frame->labels[i].used = 0;
    }
    for (i = 0; i < BAT_MAX_ARGS; i++) {
        frame->args[i][0] = '\0';
    }

    for (i = 0; i < argc && i < BAT_MAX_ARGS; i++) {
        strncpy(frame->args[i], argv[i], BAT_VAR_VALUE - 1);
        frame->args[i][BAT_VAR_VALUE - 1] = '\0';
        frame->nargs++;
    }

    /* Accept both "run demo.bat" and "run demo" (append .BAT). */
    strncpy(path, filename, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';

    result = fat_read_file(fat_current()->current_directory, path,
                           frame->buf, BAT_BUF_SIZE - 1, &bytes_read);
    if (result != 0) {
        size_t path_length = strlen(path);
        if (path_length < 4 ||
            !equals_ci(path + path_length - 4, ".bat")) {
            strncat(path, ".BAT", sizeof(path) - strlen(path) - 1);
            result = fat_read_file(fat_current()->current_directory, path,
                                   frame->buf, BAT_BUF_SIZE - 1, &bytes_read);
        }
    }

    if (result != 0) {
        vga_write(tr("run: cannot open script ", "run：无法打开脚本 "));
        vga_writeln(filename);
        frame->active = 0;
        return -1;
    }
    frame->buf[bytes_read] = '\0';

    /* Normalise CRLF / lone CR to LF. */
    {
        char *r = frame->buf;
        char *w = frame->buf;
        while (*r != '\0') {
            if (*r == '\r') {
                if (r[1] == '\n') {
                    r++;
                }
                *w++ = '\n';
            } else {
                *w++ = *r;
            }
            r++;
        }
        *w = '\0';
    }

    /*
     * Split into logical lines.  A newline inside an unclosed '(' joins the
     * next physical line with a space, so CMD's multi-line blocks
     *     if exist x (
     *         echo yes
     *     ) else (
     *         echo no
     *     )
     * arrive at the command layer as one line.
     */
    p = frame->buf;
    while (*p != '\0' && nlines < BAT_MAX_LINES) {
        char *start = p;
        int depth = 0;
        int quote = 0;

        for (;;) {
            if (*p == '\0') {
                break;
            }
            if (quote) {
                if (*p == '"') {
                    quote = 0;
                }
                p++;
                continue;
            }
            if (*p == '"') {
                quote = 1;
                p++;
                continue;
            }
            if (*p == '(') {
                depth++;
                p++;
                continue;
            }
            if (*p == ')') {
                if (depth > 0) {
                    depth--;
                }
                p++;
                continue;
            }
            if (*p == '\n') {
                if (depth > 0) {
                    /* Keep it: the statement engine treats a newline as a
                     * command separator, so "( a \n b )" runs both. */
                    p++;
                    continue;
                }
                *p = '\0';
                p++;
                break;
            }
            p++;
        }
        frame->line_off[nlines++] = (uint16_t)(start - frame->buf);
    }
    frame->nlines = (uint16_t)nlines;

    /* Pre-scan labels: a line starting with a single ':' (not '::'). */
    for (i = 0; i < nlines; i++) {
        char *t = bat_trim(frame->buf + frame->line_off[i]);
        if (t[0] == ':' && t[1] != ':' && t[1] != '\0') {
            char lname[BAT_VAR_NAME + 4];
            int ln = 0;
            const char *lp = t + 1;
            int li;

            while (*lp != '\0' && *lp != ' ' && *lp != '\t' &&
                   ln < (int)sizeof(lname) - 1) {
                lname[ln++] = *lp++;
            }
            lname[ln] = '\0';
            for (li = 0; li < BAT_MAX_LABELS; li++) {
                if (!frame->labels[li].used) {
                    frame->labels[li].used = 1;
                    strncpy(frame->labels[li].name, lname,
                            sizeof(frame->labels[li].name) - 1);
                    frame->labels[li].name[
                        sizeof(frame->labels[li].name) - 1] = '\0';
                    frame->labels[li].line = (uint16_t)i;
                    break;
                }
            }
        }
    }

    bat_depth++;
    bat_cur = frame;
    bat_args = frame->args;
    bat_nargs = frame->nargs;

    while (frame->pc < frame->nlines) {
        int pc = frame->pc;
        char *raw = frame->buf + frame->line_off[pc];
        char work[BAT_LINE_MAX];
        char expanded[BAT_EXPAND_MAX];
        char *t;
        int no_echo = 0;

        frame->pc = pc + 1; /* default: next line; goto overwrites it */

        strncpy(work, raw, BAT_LINE_MAX - 1);
        work[BAT_LINE_MAX - 1] = '\0';
        t = bat_trim(work);

        if (*t == '\0') {
            continue;
        }

        /* Comments: :: and REM (REM as a standalone word). */
        if (t[0] == ':' && t[1] == ':') {
            continue;
        }
        if (starts_with_ci(t, "rem") &&
            (t[3] == '\0' || t[3] == ' ' || t[3] == '\t')) {
            continue;
        }

        /* A bare :label line is a jump target, not a command. */
        if (t[0] == ':' && t[1] != ':') {
            continue;
        }

        /* A leading '@' suppresses echoing of that one command. */
        if (t[0] == '@') {
            no_echo = 1;
            t++;
            while (*t == ' ' || *t == '\t') {
                t++;
            }
        }

        /* Script-wide echo control: @echo off / echo on. */
        if (is_echo_switch(t, "off")) {
            frame->echo_on = 0;
            continue;
        }
        if (is_echo_switch(t, "on")) {
            frame->echo_on = 1;
            continue;
        }

        {
            int is_for = starts_with_ci(t, "for") &&
                         (t[3] == ' ' || t[3] == '\t' || t[3] == '/');
            if (is_for) {
                bat_guard_forvars = 1;
            }
            bat_expand(t, expanded, sizeof(expanded), 0, 0);
            if (is_for) {
                bat_guard_forvars = 0;
            }
        }

        if (frame->echo_on && !no_echo) {
            vga_write("> ");
            vga_writeln(expanded);
        }

        bat_exec_line(expanded);

        if (frame->goto_req >= 0) {
            frame->pc = frame->goto_req;
            frame->goto_req = -1;
        }
        if (frame->exit_req) {
            break;
        }
    }

    bat_depth--;
    if (bat_depth > 0) {
        bat_cur = &bat_stack[bat_depth - 1];
        bat_args = bat_cur->args;
        bat_nargs = bat_cur->nargs;
    } else {
        bat_cur = 0;
        bat_args = bat_empty_args;
        bat_nargs = 0;
    }
    frame->active = 0;
    return frame->exit_code >= 0 ? frame->exit_code : 0;
}

/* Parse "script.bat arg1 arg2 ..." from the remainder of a command line. */
static int bat_run_tokens(const char *rest)
{
    const char *cursor = rest;
    static char argstore[BAT_MAX_ARGS][BAT_VAR_VALUE];
    char *argv[BAT_MAX_ARGS];
    int argc = 0;

    while (argc < BAT_MAX_ARGS &&
           next_token(&cursor, argstore[argc], BAT_VAR_VALUE)) {
        argv[argc] = argstore[argc];
        argc++;
    }

    if (argc == 0) {
        vga_writeln(tr("Usage: run <script.bat> [args...]",
                       "用法：run <脚本.bat> [参数...]"));
        return -1;
    }
    return bat_run_script(argstore[0], argv, argc);
}

/*
 * ---------------------------------------------------------------------------
 * Pipe filters: find / findstr / sort / more.
 *
 * They read the left-hand side of a pipe when one is present, otherwise a file
 * named on the command line.  That is what makes "dir | find .C" useful.
 * ---------------------------------------------------------------------------
 */
static char bat_filter_buf[2048];

static const char *bat_input_text(const char *file, int *ok)
{
    uint32_t bytes = 0;

    *ok = 1;
    if (file == 0 || file[0] == '\0') {
        if (bat_pipe_in != 0) {
            return bat_pipe_in;
        }
        *ok = 0;
        return 0;
    }
    if (fat_read_file(fat_current()->current_directory, file,
                      bat_filter_buf, sizeof(bat_filter_buf) - 1,
                      &bytes) != 0) {
        *ok = 0;
        return 0;
    }
    bat_filter_buf[bytes] = '\0';
    return bat_filter_buf;
}

/* Copy one line out of *cursor, advancing past its newline. */
static int bat_next_line(const char **cursor, char *out, size_t out_size)
{
    const char *p = *cursor;
    size_t n = 0;

    if (p == 0 || *p == '\0') {
        return 0;
    }
    while (*p != '\0' && *p != '\n') {
        if (n + 1 < out_size) {
            out[n++] = *p;
        }
        p++;
    }
    out[n] = '\0';
    if (n > 0 && out[n - 1] == '\r') {
        out[n - 1] = '\0';
    }
    if (*p == '\n') {
        p++;
    }
    *cursor = p;
    return 1;
}

static int bat_contains_ci(const char *hay, const char *needle)
{
    size_t nlen = strlen(needle);
    size_t hlen = strlen(hay);
    size_t i;

    if (nlen == 0) {
        return 1;
    }
    if (nlen > hlen) {
        return 0;
    }
    for (i = 0; i + nlen <= hlen; i++) {
        size_t j;
        int same = 1;
        for (j = 0; j < nlen; j++) {
            if (char_lower((unsigned char)hay[i + j]) !=
                char_lower((unsigned char)needle[j])) {
                same = 0;
                break;
            }
        }
        if (same) {
            return 1;
        }
    }
    return 0;
}

/* find [/i] [/v] [/c] [/n] "text" [file] */
static void command_find(const char *line, int findstr)
{
    const char *cursor = line;
    char tok[32];
    char needle[BAT_VAR_VALUE];
    char file[BAT_VAR_VALUE];
    int ignore_case = 0;
    int invert = 0;
    int count_only = 0;
    int show_numbers = 0;
    int matched = 0;
    int lineno = 0;
    const char *text;
    char buf[256];
    int ok = 1;

    needle[0] = '\0';
    file[0] = '\0';

    if (!next_token(&cursor, tok, sizeof(tok))) {
        return;
    }
    for (;;) {
        const char *save = cursor;
        if (!next_token(&cursor, tok, sizeof(tok))) {
            break;
        }
        if (tok[0] == '/') {
            const char *f = tok + 1;
            while (*f != '\0') {
                switch (char_lower((unsigned char)*f)) {
                case 'i': ignore_case = 1; break;
                case 'v': invert = 1; break;
                case 'c': count_only = 1; break;
                case 'n': show_numbers = 1; break;
                default: break;
                }
                f++;
            }
            continue;
        }
        cursor = save;
        break;
    }

    if (!bat_take_quoted(&cursor, '"', needle, sizeof(needle))) {
        if (!next_token(&cursor, needle, sizeof(needle))) {
            vga_writeln(tr("find: missing search text.",
                           "find：缺少要查找的文本。"));
            shell_fail();
            return;
        }
    }
    if (!next_token(&cursor, file, sizeof(file))) {
        file[0] = '\0';
    }
    bat_unquote(file);

    text = bat_input_text(file, &ok);
    if (text == 0) {
        if (file[0] == '\0') {
            vga_writeln(tr("find: nothing to search (pipe a command or name a file).",
                           "find：没有输入（请用管道或指定文件）。"));
        } else {
            vga_write(tr("find: cannot open ", "find：无法打开 "));
            vga_writeln(file);
        }
        shell_fail();
        return;
    }

    (void)findstr;

    while (bat_next_line(&text, buf, sizeof(buf))) {
        int hit;

        lineno++;
        if (ignore_case) {
            hit = bat_contains_ci(buf, needle);
        } else {
            hit = 0;
            if (needle[0] != '\0') {
                const char *found = 0;
                const char *h = buf;
                while (*h != '\0') {
                    const char *a = h;
                    const char *b = needle;
                    while (*a != '\0' && *b != '\0' && *a == *b) {
                        a++;
                        b++;
                    }
                    if (*b == '\0') {
                        found = h;
                        break;
                    }
                    h++;
                }
                hit = found != 0;
            }
        }
        if (invert) {
            hit = !hit;
        }
        if (!hit) {
            continue;
        }
        matched++;
        if (!count_only) {
            if (show_numbers) {
                char num[12];
                bat_int_str(lineno, num, sizeof(num));
                vga_write("[");
                vga_write(num);
                vga_write("] ");
            }
            vga_writeln(buf);
        }
    }

    if (count_only) {
        char num[12];
        bat_int_str(matched, num, sizeof(num));
        vga_writeln(num);
    }
    if (matched == 0) {
        shell_fail();
    }
}

/* sort [/r] [file] */
static void command_sort(const char *line)
{
    const char *cursor = line;
    char tok[BAT_VAR_VALUE];
    char file[BAT_VAR_VALUE];
    static char work[3072];
    const char *save[160];
    int nlines = 0;
    int reverse = 0;
    const char *text;
    int ok = 1;
    int i;

    file[0] = '\0';
    if (!next_token(&cursor, tok, sizeof(tok))) {
        return;
    }
    while (next_token(&cursor, tok, sizeof(tok))) {
        if (equals_ci(tok, "/r")) {
            reverse = 1;
        } else {
            strncpy(file, tok, sizeof(file) - 1);
            file[sizeof(file) - 1] = '\0';
        }
    }
    bat_unquote(file);

    text = bat_input_text(file, &ok);
    if (text == 0) {
        vga_writeln(tr("sort: nothing to sort (pipe a command or name a file).",
                       "sort：没有输入（请用管道或指定文件）。"));
        shell_fail();
        return;
    }

    /* Copy so the lines can be NUL-terminated in place. */
    strncpy(work, text, sizeof(work) - 1);
    work[sizeof(work) - 1] = '\0';
    {
        char *q = work;
        while (*q != '\0' && nlines < 160) {
            save[nlines++] = q;
            while (*q != '\0' && *q != '\n') {
                q++;
            }
            if (*q == '\n') {
                *q = '\0';
                q++;
            }
            {
                size_t len = strlen(save[nlines - 1]);
                if (len > 0 && save[nlines - 1][len - 1] == '\r') {
                    ((char *)save[nlines - 1])[len - 1] = '\0';
                }
            }
        }
    }

    for (i = 1; i < nlines; i++) {
        const char *key = save[i];
        int j = i - 1;
        while (j >= 0 && strcmp(save[j], key) > 0) {
            save[j + 1] = save[j];
            j--;
        }
        save[j + 1] = key;
    }

    for (i = 0; i < nlines; i++) {
        vga_writeln(save[reverse ? nlines - 1 - i : i]);
    }
}

/* more [file] — paging is skipped; everything is printed. */
static void command_more(const char *line)
{
    const char *cursor = line;
    char tok[BAT_VAR_VALUE];
    const char *text;
    char buf[256];
    int ok = 1;

    tok[0] = '\0';
    if (next_token(&cursor, tok, sizeof(tok)) &&
        next_token(&cursor, tok, sizeof(tok))) {
        bat_unquote(tok);
    } else {
        tok[0] = '\0';
    }
    text = bat_input_text(tok, &ok);
    if (text == 0) {
        vga_writeln(tr("more: nothing to show.",
                       "more：没有内容。"));
        shell_fail();
        return;
    }
    while (bat_next_line(&text, buf, sizeof(buf))) {
        vga_writeln(buf);
    }
}

static void command_run(const char *line)
{
    const char *cursor = line;
    char command[16];

    /* Skip the run/batch/exec/call keyword, then parse script + args. */
    if (!next_token(&cursor, command, sizeof(command))) {
        return;
    }
    {
        int code = bat_run_tokens(cursor);
        shell_status = code < 0 ? 1 : code;
    }
}

static void command_lang(const char *line)
{
    char arg[16];

    parse_argument(line, "lang", arg, sizeof(arg));

    if (arg[0] == '\0') {
        vga_write(tr("Current language: ", "当前语言："));
        vga_writeln(lang_get() == LANG_ZH ? "中文 (zh)" : "English (en)");
        vga_writeln(tr("Usage: lang zh | lang en",
                       "用法：lang zh（中文）或 lang en（英文）"));
        return;
    }

    if (equals_ci(arg, "zh") || equals_ci(arg, "cn") ||
        equals_ci(arg, "chinese")) {
        lang_set(LANG_ZH);
        vga_clear();
        vga_writeln("MiniOS 32 位裸机外壳");
        vga_writeln("输入 help 查看全部命令。");
        vga_writeln("已切换到中文，选择已保存到 C:\\LANG.CFG，重启后保持。");
    } else if (equals_ci(arg, "en") || equals_ci(arg, "english")) {
        lang_set(LANG_EN);
        vga_clear();
        vga_writeln("MiniOS 32-bit bare-metal shell");
        vga_writeln("Type help for commands.");
        vga_writeln("Language switched to English; saved to C:\\LANG.CFG.");
    } else {
        vga_writeln(tr("Usage: lang zh | lang en",
                       "用法：lang zh（中文）或 lang en（英文）"));
    }
}

static void command_pinyin(const char *line)
{
    char arg[16];
    int on;

    parse_argument(line, "pinyin", arg, sizeof(arg));

    if (!ime_ready()) {
        ime_init();
    }
    if (!ime_ready()) {
        vga_writeln(tr("Pinyin data missing (PINYIN.DAT/HZK16/U2G.BIN).",
                       "拼音数据缺失（PINYIN.DAT/HZK16/U2G.BIN）。"));
        vga_writeln(tr("Use the v3.0 disk image or wget the data files.",
                       "请使用 v3.0 镜像，或用 wget 下载数据文件。"));
        return;
    }

    if (arg[0] == '\0') {
        on = ime_toggle();
    } else if (equals_ci(arg, "on") || equals_ci(arg, "1")) {
        if (!ime_active()) {
            on = ime_toggle();
        } else {
            on = 1;
        }
    } else if (equals_ci(arg, "off") || equals_ci(arg, "0")) {
        if (ime_active()) {
            on = ime_toggle();
        } else {
            on = 0;
        }
    } else {
        vga_writeln(tr("Usage: pinyin [on|off]",
                       "用法：pinyin [on|off]（不带参数为切换）"));
        return;
    }

    vga_write(tr("Pinyin IME: ", "拼音输入法："));
    vga_writeln(on ? tr("ON (Ctrl+Space toggles)",
                        "已开启（Ctrl+Space 切换）")
                   : tr("OFF", "已关闭"));
}

static void command_pause(void)
{
    char input[16];

    vga_writeln(tr("Press ENTER to continue...", "按回车键继续……"));
    keyboard_read_line(input, sizeof(input));
}

static void command_img(const char *line)
{
    const char *name_of_cmd = starts_with_ci(line, "view") ? "view" : "img";
    char name[128];
    int rc;
    int w;
    int h;
    int bpp;

    parse_argument(line, name_of_cmd, name, sizeof(name));
    if (name[0] == '\0') {
        vga_writeln(tr("Usage: img <file.bmp>", "用法：img <文件.bmp>"));
        shell_fail();
        return;
    }
    if (!gfx_available()) {
        vga_writeln(tr("img: the BIOS reports no VBE support.",
                       "img：这台机器的 BIOS 不支持 VBE。"));
        shell_fail();
        return;
    }
    if (gfx_set_mode(1024, 768) != 0) {
        vga_writeln(tr("img: cannot switch to a graphics mode.",
                       "img：无法切换到图形模式。"));
        shell_fail();
        return;
    }

    rc = gfx_show_bmp(name);
    w = gfx_width();
    h = gfx_height();
    bpp = gfx_bpp();

    /* Any key brings the text screen back. */
    (void)keyboard_getchar();
    gfx_restore_text();
    keyboard_flush();

    if (rc == 0) {
        vga_write(tr("img: shown on ", "img：已在 "));
        shell_print_num((uint32_t)w);
        vga_write("x");
        shell_print_num((uint32_t)h);
        vga_write("x");
        shell_print_num((uint32_t)bpp);
        vga_writeln(tr("; text mode restored.", " 上显示，已恢复文本模式。"));
    } else if (rc == 1) {
        vga_writeln(tr("img: only uncompressed 24/32 bpp BMP is supported.",
                       "img：只支持未压缩的 24/32 位 BMP。"));
        shell_fail();
    } else {
        vga_writeln(tr("img: cannot read that file.",
                       "img：读不到这个文件。"));
        shell_fail();
    }
}

static void execute_command(const char *line)
{
    /* Typing a script name directly (e.g. "demo.bat arg1") runs it. */
    if (first_token_is_bat(line)) {
        bat_run_tokens(line);
        return;
    }

    if (equals_ci(line, "help")) {
        command_help();
    } else if ((line[0] == 'C' || line[0] == 'c') && line[1] == ':') {
        if (fat_select(0) == 0) {
            vga_writeln(tr("Drive C: selected.", "已切换到 C: 盘。"));
        } else {
            vga_writeln(tr("C: is not mounted.", "C: 盘未挂载。"));
        }
    } else if ((line[0] == 'D' || line[0] == 'd') && line[1] == ':') {
        if (fat_select(1) == 0) {
            vga_writeln(tr("Drive D: selected.", "已切换到 D: 盘。"));
        } else {
            vga_writeln(tr("D: is not mounted.", "D: 盘未挂载。"));
        }
    } else if (starts_with_ci(line, "cd")) {
        command_cd(line);
    } else if (starts_with_ci(line, "disk")) {
        diskman_command(line);
    } else if (equals_ci(line, "dir")) {
        if (fat_dir_foreach(fat_current()->current_directory,
                            dir_callback, 0) != 0) {
            vga_writeln(tr("dir: directory read failed.",
                           "dir：读取目录失败。"));
        }
    } else if (starts_with_ci(line, "lang") ||
               starts_with_ci(line, "language")) {
        command_lang(line);
    } else if (starts_with_ci(line, "pinyin") || equals_ci(line, "py")) {
        command_pinyin(line);
    } else if (starts_with_ci(line, "ren") ||
               starts_with_ci(line, "rename")) {
        command_rename(line);
    } else if (starts_with_ci(line, "cc")) {
        command_cc(line);
    } else if (starts_with_ci(line, "read")) {
        command_read(line);
    } else if (starts_with_ci(line, "type")) {
        command_type(line);
    } else if (starts_with_ci(line, "write")) {
        command_write(line);
    } else if (starts_with_ci(line, "del") ||
               starts_with_ci(line, "erase")) {
        command_delete(line);
    } else if (starts_with_ci(line, "mkdir") ||
               starts_with_ci(line, "md")) {
        command_mkdir(line);
    } else if (starts_with_ci(line, "rd") ||
               starts_with_ci(line, "rmdir")) {
        command_rmdir(line);
    } else if (starts_with_ci(line, "echo") ||
               starts_with_ci(line, "echo.")) {
        /* "echo." is CMD's empty-line syntax; the dot is not a token boundary. */
        command_echo(line);
    } else if (starts_with_ci(line, "copy")) {
        command_copy_con(line);
    } else if (starts_with_ci(line, "edit")) {
        command_edit(line);
    } else if (starts_with_ci(line, "findstr")) {
        command_find(line, 1);
    } else if (starts_with_ci(line, "find")) {
        command_find(line, 0);
    } else if (starts_with_ci(line, "sort")) {
        command_sort(line);
    } else if (starts_with_ci(line, "more")) {
        command_more(line);
    } else if (starts_with_ci(line, "run") ||
               starts_with_ci(line, "batch") ||
               starts_with_ci(line, "exec") ||
               starts_with_ci(line, "call")) {
        command_run(line);
    } else if (starts_with_ci(line, "set")) {
        /* Interactive SET shares the same variable table as scripts. */
        bat_do_set(line);
    } else if (starts_with_ci(line, "goto") ||
               starts_with_ci(line, "shift") ||
               starts_with_ci(line, "if") ||
               starts_with_ci(line, "for")) {
        vga_writeln(tr("That command is only available inside a .bat script.",
                       "该命令只能在 .bat 脚本中使用。"));
    } else if (equals_ci(line, "pause")) {
        command_pause();
    } else if (equals_ci(line, "cls")) {
        vga_clear();
    } else if (equals_ci(line, "ver")) {
        vga_write("MiniOS 32-bit bare-metal shell v");
        vga_writeln(MINIOS_VERSION);
    } else if (equals_ci(line, "ai") || starts_with_ci(line, "ai")) {
        command_ai(line);
    } else if (starts_with_ci(line, "update")) {
        char update_target[160];
        parse_argument(line, "update", update_target, sizeof(update_target));
        update_run(update_target, 1);
    } else if (starts_with_ci(line, "wget") ||
               starts_with_ci(line, "download")) {
        command_wget(line);
    } else if (starts_with_ci(line, "img") ||
               starts_with_ci(line, "view")) {
        command_img(line);
    } else if (starts_with_ci(line, "app") ||
               starts_with_ci(line, "bin")) {
        command_app(line);
    } else if (equals_ci(line, "dhcp")) {
        net_dhcp();
    } else if (equals_ci(line, "netinfo")) {
        net_info();
    } else if (equals_ci(line, "chat")) {
        chat_run();
    } else if (equals_ci(line, "nicstats")) {
        nic_debug_stats();
    } else if (equals_ci(line, "arp")) {
        net_arp_dump();
    } else if (starts_with_ci(line, "ping")) {
        char ping_arg[64];
        uint32_t ping_ip;
        parse_argument(line, "ping", ping_arg, sizeof(ping_arg));
        if (ping_arg[0] == '\0' || net_parse_ip(ping_arg, &ping_ip) != 0) {
            vga_writeln("Usage: ping <a.b.c.d>");
            shell_fail();
        } else if (net_ping(ping_ip) != 0) {
            shell_fail();
        }
    } else if (equals_ci(line, "trap")) {
        __asm__ volatile("int $0x80");
    } else if (equals_ci(line, "exit")) {
        /* Always leave the shell and return to the desktop. */
        shell_leave_requested = 1;
    } else if (equals_ci(line, "shutdown") || equals_ci(line, "poweroff")) {
        system_shutdown();
    } else if (equals_ci(line, "desktop")) {
        shell_leave_requested = 1;
    } else {
        vga_write(tr("Unknown command: ", "未知命令："));
        vga_writeln(line);
        vga_writeln(tr("Type help for available commands.",
                       "输入 help 查看可用命令。"));
        shell_fail();
    }
}

static void shell_run_impl(int desktop_mode)
{
    shell_desktop_mode = desktop_mode;
    shell_leave_requested = 0;

    vga_writeln(tr("MiniOS 32-bit bare-metal shell",
                   "MiniOS 32 位裸机外壳"));
    if (desktop_mode) {
        vga_writeln(tr("Type help for commands. Type exit or desktop to return.",
                       "输入 help 查看命令列表；输入 exit 或 desktop 返回桌面。"));
    } else {
        vga_writeln(tr("Type help for commands.",
                       "输入 help 查看命令列表。"));
    }

    while (!shell_leave_requested) {
        print_prompt();
        keyboard_read_line(line_buffer, sizeof(line_buffer));

        if (line_buffer[0] == '\0') {
            continue;
        }

        /* Interactive %VAR% / %1..%9 expansion.  Lines without '%' take the
           exact original path so ordinary commands are untouched. */
        if (strchr(line_buffer, '%') != 0) {
            static char interactive_expanded[BAT_EXPAND_MAX];
            bat_expand(line_buffer, interactive_expanded,
                       sizeof(interactive_expanded), 0, 0);
            execute_command(interactive_expanded);
        } else {
            execute_command(line_buffer);
        }
    }
    shell_desktop_mode = 0;
    shell_leave_requested = 0;
}

void shell_run(void)
{
    shell_run_impl(0);
}

void shell_run_desktop(void)
{
    shell_run_impl(1);
}

/* Desktop C icon: execute `cc <filename>` through the normal command path
   so output, errors and the prompt behave exactly like the shell. */
void shell_run_cc_file(const char *filename)
{
    char line[140];

    if (filename == 0 || filename[0] == '\0') {
        return;
    }
    strcpy(line, "cc ");
    strncat(line, filename, sizeof(line) - strlen(line) - 1);
    command_cc(line);
}
