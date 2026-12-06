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

static void test_untagged_fallback(void)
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
    printf("B24 untagged fallback PID=0x102 pts_ms=%lld payload=80fff0; TOT PID=0x14\n", (long long)b.pts_ms);
    ts_sideband_destroy(s); close(fd[0]); close(fd[1]);
}

static void test_arib_component_tag_priority(void)
{
    int fd[2]; assert(pipe(fd) == 0);
    struct ts_sideband *s = ts_sideband_create(fd[1], 101, NULL, NULL); assert(s);
    unsigned char pat[] = {0, 0x00, 0xb0, 0x0d, 0, 1, 0xc1, 0, 0, 0, 101, 0xe1, 0xf0, 0, 0, 0, 0};
    /* PMT with 5 ES entries:
     * - video PID 0x101 (H.264)
     * - secondary caption PID 0x131 (tag 0x31, data_comp 0x0008)
     * - primary caption PID 0x130 (data_comp 0x0008 BEFORE tag 0x30)
     * - superimpose PID 0x138 (tag 0x38, data_comp 0x0008) -> must be rejected
     * - 1-seg caption PID 0x187 (tag 0x87, data_comp 0x0008) -> must be rejected
     */
    unsigned char pmt[] = {
        0, 0x02, 0xb0, 0x42, 0, 101, 0xc1, 0, 0, 0xe1, 0x01, 0xf0, 0,
        0x1b, 0xe1, 0x01, 0xf0, 0,
        0x06, 0xe1, 0x31, 0xf0, 7, 0x52, 1, 0x31, 0xfd, 2, 0x00, 0x08,
        0x06, 0xe1, 0x30, 0xf0, 7, 0xfd, 2, 0x00, 0x08, 0x52, 1, 0x30,
        0x06, 0xe1, 0x38, 0xf0, 7, 0x52, 1, 0x38, 0xfd, 2, 0x00, 0x08,
        0x06, 0xe1, 0x87, 0xf0, 7, 0x52, 1, 0x87, 0xfd, 2, 0x00, 0x08,
        0, 0, 0, 0
    };
    send_packet(s, 0, pat, sizeof(pat));
    send_packet(s, 0x1f0, pmt, sizeof(pmt));

    unsigned char video[] = {0, 0, 1, 0xe0, 0, 8, 0x80, 0x80, 5, 0, 0, 0, 0, 0};
    encode_pts(video + 9, 900000);
    send_packet(s, 0x101, video, sizeof(video));

    unsigned char wrong[] = {0, 0, 1, 0xbd, 0, 11, 0x80, 0x80, 5, 0, 0, 0, 0, 0, 0x80, 0xff, 0x99};
    unsigned char right[] = {0, 0, 1, 0xbd, 0, 11, 0x80, 0x80, 5, 0, 0, 0, 0, 0, 0x80, 0xff, 0xf0};
    encode_pts(wrong + 9, 918000);
    encode_pts(right + 9, 927000);
    send_packet(s, 0x131, wrong, sizeof(wrong));
    send_packet(s, 0x138, wrong, sizeof(wrong));
    send_packet(s, 0x187, wrong, sizeof(wrong));
    send_packet(s, 0x130, right, sizeof(right));

    AugmaSidebandHdr h; AugmaSbB24 b; unsigned char payload[16];
    assert(read(fd[0], &h, sizeof(h)) == sizeof(h));
    assert(h.type == AUGMA_SB_B24 && h.size == sizeof(b) + 3);
    assert(read(fd[0], &b, sizeof(b)) == sizeof(b) && b.pts_ms == 10300);
    assert(read(fd[0], payload, 3) == 3 && !memcmp(payload, right + 14, 3));

    /* PMT with ONLY superimpose (0x38) and 1-seg (0x87): must select NO caption PID */
    unsigned char pmt_no_cap[] = {
        0, 0x02, 0xb0, 0x2a, 0, 101, 0xc3, 0, 0, 0xe1, 0x01, 0xf0, 0,
        0x1b, 0xe1, 0x01, 0xf0, 0,
        0x06, 0xe1, 0x38, 0xf0, 7, 0x52, 1, 0x38, 0xfd, 2, 0x00, 0x08,
        0x06, 0xe1, 0x87, 0xf0, 7, 0x52, 1, 0x87, 0xfd, 2, 0x00, 0x08,
        0, 0, 0, 0
    };
    send_packet(s, 0x1f0, pmt_no_cap, sizeof(pmt_no_cap));
    send_packet(s, 0x138, wrong, sizeof(wrong));
    send_packet(s, 0x187, wrong, sizeof(wrong));
    unsigned char tot[] = {0, 0x73, 0x70, 0x05, 1, 2, 3, 4, 5};
    send_packet(s, 0x14, tot, sizeof(tot));
    assert(read(fd[0], &h, sizeof(h)) == sizeof(h) && h.type == AUGMA_SB_TS && h.size == 188);
    unsigned char ts_pkt[188];
    assert(read(fd[0], ts_pkt, 188) == 188 && ts_pkt[2] == 0x14);

    printf("B24 ARIB tag priority PID=0x130 (tag 0x30 > 0x31; rejected 0x38/0x87) OK\n");
    ts_sideband_destroy(s); close(fd[0]); close(fd[1]);
}

static void test_ts_scrambling_detection(void)
{
    struct ts_sideband *s = ts_sideband_create(-1, 191, NULL, NULL);
    assert(s);
    unsigned char pat[] = {0, 0x00, 0xb0, 0x0d, 0, 1, 0xc1, 0, 0, 0, 191, 0xe1, 0x01, 0, 0, 0, 0};
    /* PMT: MPEG2 video PID 0x111, AAC audio PID 0x112 */
    unsigned char pmt[] = {
        0, 0x02, 0xb0, 0x17, 0, 191, 0xc1, 0, 0, 0xe1, 0x11, 0xf0, 0,
        0x02, 0xe1, 0x11, 0xf0, 0,
        0x0f, 0xe1, 0x12, 0xf0, 0,
        0, 0, 0, 0
    };
    send_packet(s, 0, pat, sizeof(pat));
    send_packet(s, 0x101, pmt, sizeof(pmt));

    /* Adaptation-field-only PCR packet on video PID (tsc=0, af=2 -> no payload): must NOT count as clear */
    unsigned char af_only[188];
    memset(af_only, 0xff, sizeof(af_only));
    af_only[0] = 0x47; af_only[1] = 0x01; af_only[2] = 0x11; af_only[3] = 0x20; af_only[4] = 183; af_only[5] = 0x10;
    ts_sideband_feed(s, af_only, sizeof(af_only));

    /* Scrambled video (tsc=2) and audio (tsc=3) payload packets */
    unsigned char scr_v[188], scr_a[188];
    memset(scr_v, 0xaa, sizeof(scr_v));
    scr_v[0] = 0x47; scr_v[1] = 0x01; scr_v[2] = 0x11; scr_v[3] = 0x90; /* tsc=2, payload only */
    memset(scr_a, 0xbb, sizeof(scr_a));
    scr_a[0] = 0x47; scr_a[1] = 0x01; scr_a[2] = 0x12; scr_a[3] = 0xd0; /* tsc=3, payload only */
    for (int i = 0; i < 12; i++) {
        ts_sideband_feed(s, scr_v, sizeof(scr_v));
        ts_sideband_feed(s, scr_a, sizeof(scr_a));
    }

    uint64_t scrambled = 0, clear = 0;
    ts_sideband_scrambling(s, &scrambled, &clear);
    assert(scrambled == 24 && clear == 0);

    /* Once a clear payload packet arrives, clear_pkts increments */
    unsigned char clr_v[188];
    memset(clr_v, 0x00, sizeof(clr_v));
    clr_v[0] = 0x47; clr_v[1] = 0x01; clr_v[2] = 0x11; clr_v[3] = 0x10; /* tsc=0, payload only */
    ts_sideband_feed(s, clr_v, sizeof(clr_v));
    ts_sideband_scrambling(s, &scrambled, &clear);
    assert(scrambled == 24 && clear == 1);

    printf("TS scrambling detection OK (scrambled=%llu clear=%llu)\n",
           (unsigned long long)scrambled, (unsigned long long)clear);
    ts_sideband_destroy(s);
}

int main(void)
{
    test_untagged_fallback();
    test_arib_component_tag_priority();
    test_ts_scrambling_detection();
    return 0;
}
