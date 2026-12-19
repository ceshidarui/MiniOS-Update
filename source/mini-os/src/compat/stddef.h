#ifndef MINIOS_COMPAT_STDDEF_H
#define MINIOS_COMPAT_STDDEF_H

/* Minimal freestanding size/NULL definitions. */
typedef unsigned long size_t;
typedef long ptrdiff_t;

#ifndef NULL
#define NULL ((void *)0)
#endif

#endif
