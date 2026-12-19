#ifndef MINIOS_DL_H
#define MINIOS_DL_H

#include <stdint.h>

/*
 * Direct-link downloader: GET one URL and stream the body straight into a
 * FAT12 file.  HTTP and HTTPS (TLS 1.2) both work, redirects are followed,
 * chunked bodies are decoded, and a failed transfer leaves no half file.
 */
int dl_fetch_to(uint32_t directory_cluster, const char *name,
                const char *url, uint32_t *bytes_out);

#endif
