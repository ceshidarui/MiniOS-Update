#ifndef MINIOS_CC_H
#define MINIOS_CC_H

#include <stdint.h>

/*
 * MiniOS C-subset interpreter (cc) plus the MOSCCBIN bytecode container.
 *
 * Language: int/double/char/void, unsigned, struct/union/enum/typedef,
 * multi-level pointers, arrays (up to 3D, VLA, initialiser lists), function
 * pointers and function-pointer arrays, if/while/for/do-while/switch/case/
 * default, break/continue/return, sizeof, object-like #define and #include
 * (disk headers plus built-in stdio/string/stdlib/ctype/stdint/stdbool/
 * limits headers).
 *
 * Built-in library: printf family (%d %i %x %p %f %c %s %u %o %e %g and l/h
 * length modifiers), putchar/puts, strlen/strcpy/strncpy/strcat/strncat/
 * strcmp/strncmp/strchr, memcpy/memmove/memset/memcmp, atoi/atof,
 * rand/srand, sprintf/snprintf, malloc/calloc/realloc/free, ctype helpers,
 * and FAT12 file IO (fopen/fclose/fread/fwrite/fgets/fputs/fputc/feof/
 * ftell/fseek/rewind).
 *
 * cc_run()/cc_run_pp() interpret source directly.  cc_compile_source()
 * preprocesses + parses and serialises a MOSCCBIN image; cc_run_snapshot()
 * runs that image.  MOSCCBIN is a MiniOS-only bytecode container executed by
 * this interpreter -- it is NOT a native x86/Windows executable.
 *
 * Returns 0 on success, a negative number on a syntax/runtime error (the
 * message is printed through the same console as program output).
 */
int cc_run(const char *source, uint32_t length);

/*
 * Same as cc_run(), but first expands #include lines: quoted headers are
 * read from the current FAT12 directory, angle-bracket headers fall back to
 * the built-in standard headers.  Includes may nest up to three levels.
 *
 * Returns 0 on success, -4 when an include cannot be resolved.
 */
int cc_run_pp(const char *source, uint32_t length);

/*
 * Run a compiled MiniOS bytecode image (magic "MOSCCBIN").  This is the
 * container produced by cc_compile_source(); it is interpreted by the same
 * cc engine and is not a native x86/Windows executable.
 */
int cc_run_snapshot(const unsigned char *ptr, uint32_t length);

/*
 * Preprocess + parse source and write a MOSCCBIN image to out_path on the
 * current FAT12 directory.  The image is serialized into caller buffer
 * out_buf (out_cap bytes); it may alias source.  Returns 0 on success.
 */
int cc_compile_source(const char *source, uint32_t length,
                      unsigned char *out_buf, int out_cap,
                      const char *out_path);

/* Magic bytes of a compiled cc image, used by shell/app to detect it. */
#define CC_BIN_MAGIC "MOSCCBIN"

#endif
