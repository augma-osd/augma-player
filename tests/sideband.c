#include "sideband.h"
#include <augma/protocol/sideband.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void send_packet(struct ts_sideband *s, unsigned pid, const unsigned char *data, size_t len)
{
    unsigned char packet[188];
    memset(packet, 0xff, sizeof(packet));
    packet[0] = 0x47; packet[1] = 0x40 | (pid >> 8); packet[2] = pid; packet[3] = 0x10;
    memcpy(packet + 4, data, len);
    ts_sideband_feed(s, packet, sizeof(packet));
}

static void encode_pts(unsigned char *p, unsigned long long pts)
{
    p[0] = 0x21 | ((pts >> 29) & 0x0e); p[1] = pts >> 22;
    p[2] = 1 | ((pts >> 14) & 0xfe); p[3] = pts >> 7; p[4] = 1 | ((pts << 1) & 0xfe);
}

int main(void)
{
    int fd[2]; assert(pipe(fd) == 0);
    struct ts_sideband *s = ts_sideband_create(fd[1], 100, NULL, NULL); assert(s);
    unsigned char pat[] = {0, 0x00, 0xb0, 0x0d, 0, 1, 0xc1, 0, 0, 0, 100, 0xe1, 0, 0, 0, 0, 0};
    unsigned char pmt[] = {0, 0x02, 0xb0, 0x1b, 0, 100, 0xc1, 0, 0, 0xe1, 1, 0xf0, 0,
        0x1b, 0xe1, 1, 0xf0, 0, 0x06, 0xe1, 2, 0xf0, 4, 0xfd, 2, 0, 8, 0, 0, 0, 0};
    send_packet(s, 0, pat, sizeof(pat)); send_packet(s, 0x100, pmt, sizeof(pmt));
    unsigned char video[] = {0, 0, 1, 0xe0, 0, 8, 0x80, 0x80, 5, 0, 0, 0, 0, 0};
    encode_pts(video + 9, 900000); send_packet(s, 0x101, video, sizeof(video));
    unsigned char cap[] = {0, 0, 1, 0xbd, 0, 11, 0x80, 0x80, 5, 0, 0, 0, 0, 0, 0x80, 0xff, 0xf0};
    encode_pts(cap + 9, 909000); send_packet(s, 0x103, cap, sizeof(cap)); send_packet(s, 0x102, cap, sizeof(cap));
    unsigned char tot[] = {0, 0x73, 0x70, 0x05, 1, 2, 3, 4, 5}; send_packet(s, 0x14, tot, sizeof(tot));
    AugmaSidebandHdr h; AugmaSbB24 b; unsigned char payload[188];
    assert(read(fd[0], &h, sizeof(h)) == sizeof(h)); assert(h.type == AUGMA_SB_B24 && h.size == sizeof(b) + 3);
    assert(read(fd[0], &b, sizeof(b)) == sizeof(b) && b.pts_ms == 10100);
    assert(read(fd[0], payload, 3) == 3 && !memcmp(payload, cap + 14, 3));
    assert(read(fd[0], &h, sizeof(h)) == sizeof(h) && h.type == AUGMA_SB_TS && h.size == 188);
    assert(read(fd[0], payload, 188) == 188 && payload[2] == 0x14 && !memcmp(payload + 4, tot, sizeof(tot)));
    printf("B24 selected PID=0x102 pts_ms=%lld payload=80fff0; TOT PID=0x14\n", (long long)b.pts_ms);
    ts_sideband_destroy(s); close(fd[0]); close(fd[1]); return 0;
}
