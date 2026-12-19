#ifndef MINIOS_SHELL_H
#define MINIOS_SHELL_H

void shell_run(void);
void shell_run_desktop(void);
/* Run one C source file through the built-in cc interpreter (desktop icon). */
void shell_run_cc_file(const char *filename);

#endif
