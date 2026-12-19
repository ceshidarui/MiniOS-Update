/*
 * End-to-end UDP test for the portable chat state machine on Linux.
 *
 * Uses the same chat_proto.h frames and the same pairing / ACK / retransmit
 * flow as the Windows client, but with plain BSD sockets so it can run on the
 * build machine.  Run together with test_peer.py, which plays the part of a
 * MiniOS chat.c peer.
 *
 *   127.0.0.1:51515  <- this client
 *   127.0.0.2:51515  <- python peer
 *
 * Both sides therefore send from source port 51515, exactly like chat.c
 * requires.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include "chat_proto.h"

static long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec * 1000L + tv.tv_usec / 1000L;
}

#define MSG_TEXT "你好 MiniOS"
#define MSG_LEN  ((int)strlen(MSG_TEXT))

int main(void)
{
    int fd;
    struct sockaddr_in me, peer;
    unsigned char buf[1500];
    unsigned char pkt[MC_PKT_MAX];
    int paired = 0, acked = 0, got_peer_msg = 0;
    char peer_text[MC_MAX_DATA + 1];
    uint16_t my_seq = 1;
    long t0, last_hello = 0, send_at = 0, retry_at = 0;
    int tries = 0;
    mc_seen seen;

    peer_text[0] = '\0';
    mc_seen_clear(&seen);

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { perror("socket"); return 1; }

    memset(&me, 0, sizeof(me));
    me.sin_family = AF_INET;
    me.sin_port = htons(MC_PORT);
    inet_pton(AF_INET, "127.0.0.1", &me.sin_addr);
    if (bind(fd, (struct sockaddr *)&me, sizeof(me)) != 0) {
        perror("bind 127.0.0.1:51515");
        return 1;
    }

    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_port = htons(MC_PORT);
    inet_pton(AF_INET, "127.0.0.2", &peer.sin_addr);

    printf("[client] bound 127.0.0.1:%d, peer 127.0.0.2:%d\n", MC_PORT, MC_PORT);
    fflush(stdout);

    t0 = now_ms();
    while (now_ms() - t0 < 6000) {
        struct timeval tv = {0, 50000};
        fd_set rfds;
        long now = now_ms();
        int n;

        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        if (select(fd + 1, &rfds, NULL, NULL, &tv) > 0) {
            n = (int)recv(fd, buf, sizeof(buf), 0);
            if (n > 0) {
                int type = 0, plen = 0;
                uint16_t seq = 0;
                if (mc_parse(buf, n, &type, &seq, &plen) == 0) {
                    if (!paired) {
                        paired = 1;
                        send_at = now + 100;
                        printf("[client] paired (by type=%d)\n", type);
                        fflush(stdout);
                    }
                    if (type == MC_T_MSG) {
                        if (!mc_seen_put(&seen, seq)) {
                            memcpy(peer_text, buf + MC_HDR, (size_t)plen);
                            peer_text[plen] = '\0';
                            got_peer_msg = 1;
                            printf("[client] got MSG seq=%u: %s\n", seq, peer_text);
                            fflush(stdout);
                        }
                        {
                            int m = mc_build(pkt, MC_T_ACK, seq, NULL, 0);
                            sendto(fd, pkt, (size_t)m, 0, (struct sockaddr *)&peer, sizeof(peer));
                        }
                    } else if (type == MC_T_ACK) {
                        if (seq == 1) acked = 1;
                    }
                }
            }
        }

        now = now_ms();
        if (!paired) {
            if (now - last_hello >= 500) {
                int m = mc_build(pkt, MC_T_HELLO, 0, NULL, 0);
                sendto(fd, pkt, (size_t)m, 0, (struct sockaddr *)&peer, sizeof(peer));
                last_hello = now;
            }
        } else {
            if (send_at && now >= send_at && tries == 0) {
                int m = mc_build(pkt, MC_T_MSG, my_seq,
                                 (const unsigned char *)MSG_TEXT, MSG_LEN);
                sendto(fd, pkt, (size_t)m, 0, (struct sockaddr *)&peer, sizeof(peer));
                tries = 1;
                retry_at = now + 500;
                printf("[client] sent MSG seq=%u\n", my_seq);
                fflush(stdout);
            }
            if (tries > 0 && !acked && now >= retry_at) {
                if (tries >= 6) {
                    printf("[client] gave up after 6 tries\n");
                    break;
                }
                {
                    int m = mc_build(pkt, MC_T_MSG, my_seq,
                                     (const unsigned char *)MSG_TEXT, MSG_LEN);
                    sendto(fd, pkt, (size_t)m, 0, (struct sockaddr *)&peer, sizeof(peer));
                }
                tries++;
                retry_at = now + 500;
            }
            if (acked && got_peer_msg) break;
        }
    }

    close(fd);
    printf("[client] RESULT paired=%d acked=%d peer_msg=%d text=\"%s\"\n",
           paired, acked, got_peer_msg, peer_text);
    return (acked && got_peer_msg) ? 0 : 1;
}