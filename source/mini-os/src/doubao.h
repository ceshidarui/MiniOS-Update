#ifndef MINIOS_DOUBAO_H
#define MINIOS_DOUBAO_H

#include <stdint.h>

/*
 * Chat with the Doubao web app straight from MiniOS.
 *
 * The web API is reached over the ordinary TLS client: a single JSON POST
 * to https://www.doubao.com/chat/completion, answered with a Server-Sent
 * Events stream.  The only credential is the browser `sessionid` cookie,
 * which lives in C:\AI.CFG so it survives a reboot.
 */
int doubao_chat(const char *text);       /* send one message, print reply */
int doubao_set_key(const char *sid);     /* store sessionid in AI.CFG */
int doubao_clear_key(void);
int doubao_key_status(void);             /* 1 = configured, 0 = not */
int doubao_selftest(void);               /* offline reply-path check */
int doubao_ctx(void);                    /* report current conversation */
int doubao_end(int force);                    /* delete it server side + forget */

#endif