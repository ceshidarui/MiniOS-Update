#ifndef MINIOS_UPDATE_H
#define MINIOS_UPDATE_H

#include <stdint.h>

/* Version this kernel reports (also printed by `ver`). */
#define MINIOS_VERSION "3.0.1"

/* Where the update manifest lives. */
#define UPDATE_HOST "raw.githubusercontent.com"
#define UPDATE_PORT 443
#define UPDATE_PATH "/ceshidarui/MiniOS-Update/main/update.txt"

/*
 * Boot-time check.  Never blocks the boot for long: every network step is
 * bounded and every failure prints one line and returns.
 */
void update_boot_check(void);

/*
 * Boot-time auto-check switch, persisted in C:\UPDATE.CFG ("on\n" / "off\n").
 * Missing file means enabled (the historical default).  Toggled from the
 * desktop Start menu (Settings); the update can also be started manually there.
 */
int  update_auto_enabled(void);
void update_auto_set(int on);

/*
 * Interactive check.  `target` may be empty (use the built-in GitHub
 * defaults) or "host[:port]/path".  Returns 0 when up to date or skipped,
 * 1 when a newer image was found, -1 on error.
 */
int update_run(const char *target, int interactive);

#endif
