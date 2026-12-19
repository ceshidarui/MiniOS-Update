#ifndef MINIOS_APP_H
#define MINIOS_APP_H

#include <stdint.h>

/*
 * External application loader.
 *
 * An app is a flat 32-bit binary (produced with `nasm -f bin` or
 * `ld -Ttext=... -e _start` + `objcopy -O binary`) loaded at APP_LOAD_ADDR
 * and entered as a function with its own stack.  It talks back to the kernel
 * through `int 0x80`:
 *
 *   eax = function number, ebx/ecx/edx/esi = arguments, result in eax
 *   (negative values are errors)
 *
 *   0x00 ping                      -> returns MOS_APP_MAGIC, used to probe
 *   0x01 write(ptr, len)           -> 0
 *   0x02 exit(code)                -> does not return
 *   0x03 read_at(name, off, buf, n)-> bytes read, or negative
 *   0x04 size(name)                -> file size, or negative
 *   0x05 writer_open(name)         -> 0, or negative
 *   0x06 writer_write(buf, n)      -> 0, or negative
 *   0x07 writer_close(ok)          -> 0
 *   0x08 cls()                     -> 0
 *   0x09 putc(ch)                  -> 0
 *   0x0A gfx_mode(w, h)            -> 0 on success, negative when no VBE
 *   0x0B gfx_pixel(x, y, rgb)      -> 0
 *   0x0C gfx_clear(rgb)            -> 0
 *   0x0D gfx_text()                -> back to 80x25 text mode
 *   0x0E sleep(ms)                 -> 0
 *   0x0F argc()                    -> argument count (0 when none given)
 *   0x10 argv(index)               -> char* argument, or 0 if out of range
 *   0x11 getchar()                 -> blocks, returns the key (0..255, or a
 *                                     KEY_* code above 0xFF for arrows etc.)
 *   0x12 poll_char()               -> same, but -1 when no key is pending
 *   0x13 mkdir(path)               -> 0, or negative
 *   0x14 listdir(path,buf,n)       -> bytes written ('\n' separated names),
 *                                     or -1; "."/".." are omitted
 *   0x15 unlink(path)              -> 0, or negative (file only)
 *   0x16 rmdir(path)               -> 0, or negative (empty directory only)
 *   0x17 stat(path,out[3])         -> 0/-1; out = {mode, size, attr},
 *                                     mode 0x4000 dir / 0x8000 file
 *
 * Arguments come from the shell: "app CONV.BIN IN.PNG OUT.BMP" passes
 * argc=2, argv[0]="IN.PNG", argv[1]="OUT.BMP" (the image name is not
 * included).  The pointers stay valid until the app returns.
 *
 * File paths may contain subdirectories, e.g. "DIR/SUB/F.TXT" or
 * "/DIR/F.TXT"; '/' and '\\' both separate components, a leading '/' means
 * the root, otherwise the shell's current directory is used.  Every path
 * component is still limited to the FAT12 8.3 form (longer names are
 * truncated by the FAT layer).  All pointers are absolute physical
 * addresses inside the app's own image.
 */

#define APP_LOAD_ADDR   0x340000u   /* 3.25 MiB, above all kernel data */
#define APP_STACK_TOP   0x400000u   /* 4 MiB, grows down */
#define APP_MAX_SIZE    0x40000u    /* 256 KiB */
#define MOS_APP_MAGIC   0x334D4F53u /* "SOM3" little endian */

void syscall_handler(uint32_t *regs);
void app_init(void);
void app_sleep_init(void);

/* Returns the app exit code, or a negative error:
 *   -1 no such file, -2 too large, -3 read error, -4 not a valid app. */
int  app_run(const char *filename);
int  app_run_argv(const char *filename, int argc, const char **argv);

#endif