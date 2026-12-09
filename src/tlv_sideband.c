#include "tlv_sideband.h"
#include <augma/protocol/feed.h>
#include <augma/protocol/sideband.h>
#include <aribtlv/aribtlv.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct tlv_sideband {
    int fd;
    AugmaFeed *feed;
    aribtlv_demuxer *demux;
    pthread_mutex_t mu;
    uint64_t av_scrambled_pkts;
    uint64_t av_clear_pkts;
    uint8_t *scan_buf;
    size_t scan_len;
    size_t scan_cap;
    struct { uint64_t id; uint16_t packet; int dual; } audio[16];
    int audio_count;
    int reset_pending;
    uint16_t reset_service;
};

static uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void inspect_mmtp_scrambling(struct tlv_sideband *s, const uint8_t *m, size_t len)
{
    if (len < 12) return;
    if ((m[0] >> 6) != 0) return;
    uint8_t payload_type = m[1] & 0x3fu;
    if (payload_type != 0x00u) return; /* MPU media only */

    int pkt_cnt_flag = (m[0] >> 5) & 1;
    int ext_flag = (m[0] >> 1) & 1;
    size_t off = 12u + (pkt_cnt_flag ? 4u : 0u);
    if (off > len) return;

    int scrambled = 0;
    if (ext_flag) {
        if (len - off < 4u) return;
        uint16_t ext_type = rd_be16(m + off);
        size_t ext_len = rd_be16(m + off + 2);
        off += 4u;
        if (ext_len > len - off) return;
        if (ext_type == 0x0000u) {
            size_t cur = 0;
            while (cur + 4u <= ext_len) {
                uint16_t hdr = rd_be16(m + off + cur);
                uint16_t sub_type = hdr & 0x7fffu;
                int sub_end = (hdr & 0x8000u) != 0;
                size_t sub_len = rd_be16(m + off + cur + 2);
                cur += 4u;
                if (sub_len > ext_len - cur) break;
                if (sub_type == 0x0001u && sub_len >= 1u) {
                    uint8_t enc = (m[off + cur] >> 3) & 0x03u;
                    if (enc >= 2u) scrambled = 1;
                }
                cur += sub_len;
                if (sub_end) break;
            }
        }
    }

    pthread_mutex_lock(&s->mu);
    if (scrambled) s->av_scrambled_pkts++;
    else s->av_clear_pkts++;
    pthread_mutex_unlock(&s->mu);
}

static void scan_tlv_scrambling(struct tlv_sideband *s, const uint8_t *data, size_t size)
{
    if (!size) return;
    if (s->scan_len + size > s->scan_cap) {
        size_t ncap = s->scan_cap ? s->scan_cap : 8192u;
        while (ncap < s->scan_len + size) {
            if (ncap > (1u << 20)) { s->scan_len = 0; return; }
            ncap *= 2u;
        }
        uint8_t *nbuf = realloc(s->scan_buf, ncap);
        if (!nbuf) { s->scan_len = 0; return; }
        s->scan_buf = nbuf;
        s->scan_cap = ncap;
    }
    memcpy(s->scan_buf + s->scan_len, data, size);
    s->scan_len += size;

    size_t pos = 0;
    while (pos + 4u <= s->scan_len) {
        if (s->scan_buf[pos] != 0x7fu) {
            pos++;
            continue;
        }
        uint8_t ptype = s->scan_buf[pos + 1];
        if (!(ptype == 1 || ptype == 2 || ptype == 3 || ptype == 0xfe || ptype == 0xff)) {
            pos++;
            continue;
        }
        size_t plen = rd_be16(s->scan_buf + pos + 2);
        if (pos + 4u + plen > s->scan_len) break;
        const uint8_t *payload = s->scan_buf + pos + 4u;
        if (ptype == 0x03u && plen >= 3u) {
            uint8_t mode = payload[2];
            size_t hdr_len = 0;
            int valid = 1;
            if (mode == 0x60u) hdr_len = 42u;
            else if (mode == 0x61u) hdr_len = 0u;
            else if (mode == 0x20u) hdr_len = 20u;
            else if (mode == 0x21u) hdr_len = 2u;
            else valid = 0;
            if (valid && plen > 3u + hdr_len)
                inspect_mmtp_scrambling(s, payload + 3u + hdr_len, plen - 3u - hdr_len);
        }
        pos += 4u + plen;
    }
    if (pos > 0) {
        if (pos < s->scan_len)
            memmove(s->scan_buf, s->scan_buf + pos, s->scan_len - pos);
        s->scan_len -= pos;
    }
}

static void track_event(struct tlv_sideband *s, const aribtlv_track_info *track, uint32_t type)
{
    if (s->fd < 0 || track->kind != ARIBTLV_TRACK_SUBTITLE) return;
    AugmaSidebandHdr h = { type, sizeof(AugmaSbTrack) };
    AugmaSbTrack t = { .id = track->track_id };
    if (type == AUGMA_SB_TLV_TRACK && track->language)
        snprintf(t.language, sizeof(t.language), "%s", track->language);
    (void)augma_sideband_write(s->fd, &h, sizeof(h));
    (void)augma_sideband_write(s->fd, &t, sizeof(t));
}
static void track(void *ctx, const aribtlv_track_info *t)
{
    struct tlv_sideband *s = ctx;
    if (t->kind == ARIBTLV_TRACK_AUDIO) {
        pthread_mutex_lock(&s->mu);
        int i;
        for (i = 0; i < s->audio_count && s->audio[i].id != t->track_id; i++);
        if (i < 16) {
            if (i == s->audio_count) s->audio_count++;
            s->audio[i].id = t->track_id;
            s->audio[i].packet = t->packet_id;
            s->audio[i].dual = t->has_audio && (t->audio_component_type & 0x1f) == 2;
        }
        pthread_mutex_unlock(&s->mu);
    }
    track_event(ctx, t, AUGMA_SB_TLV_TRACK);
}
static void removed(void *ctx, const aribtlv_track_info *t) {
    struct tlv_sideband *s = ctx;
    if (t->kind == ARIBTLV_TRACK_AUDIO) {
        pthread_mutex_lock(&s->mu);
        for (int i = 0; i < s->audio_count; i++) if (s->audio[i].id == t->track_id) {
            memmove(&s->audio[i], &s->audio[i + 1], (s->audio_count - i - 1) * sizeof(s->audio[0]));
            s->audio_count--;
            break;
        }
        pthread_mutex_unlock(&s->mu);
    }
    track_event(ctx, t, AUGMA_SB_TLV_REMOVED);
}

static void ntp(void *ctx, const aribtlv_transport_ntp_clock *clock)
{
    struct tlv_sideband *s = ctx;
    if (s->fd < 0 || !clock->transmit_time.timescale) return;
    int64_t unix_seconds = clock->transmit_time.value / clock->transmit_time.timescale - INT64_C(2208988800);
    AugmaSidebandHdr h = { AUGMA_SB_CLOCK, sizeof(unix_seconds) };
    (void)augma_sideband_write(s->fd, &h, sizeof(h));
    (void)augma_sideband_write(s->fd, &unix_seconds, sizeof(unix_seconds));
}

static void au(void *ctx, const aribtlv_access_unit *au)
{
    struct tlv_sideband *s = ctx;
    if (au->codec == ARIBTLV_CODEC_HEVC || au->codec == ARIBTLV_CODEC_AAC_LATM) {
        pthread_mutex_lock(&s->mu);
        s->av_clear_pkts++;
        pthread_mutex_unlock(&s->mu);
        return;
    }
    if (s->fd < 0 || au->codec != ARIBTLV_CODEC_TTML) return;
    AugmaSbAu a = {
        .id = au->track_id,
        .pts = au->pts.value,
        .reference_pts = au->subtitle_reference_start_pts.value,
        .timescale = au->pts.timescale,
        .reference_timescale = au->subtitle_reference_start_pts.timescale,
        .data_size = (uint32_t)au->size,
        .resource_count = (uint32_t)au->subtitle_resource_count,
        .discontinuity = au->discontinuity,
        .has_timing = au->has_subtitle_timing_mode,
        .timing = au->subtitle_timing_mode,
        .has_operation = au->has_subtitle_operation_mode,
        .operation = au->subtitle_operation_mode,
        .has_reference = au->has_subtitle_reference_start_pts,
    };
    AugmaSidebandHdr h = { AUGMA_SB_TLV_AU, (uint32_t)(sizeof(a) + au->size) };
    for (size_t i = 0; i < au->subtitle_resource_count; i++)
        h.size += (uint32_t)(sizeof(AugmaSbResource) + au->subtitle_resources[i].size);
    (void)augma_sideband_write(s->fd, &h, sizeof(h));
    (void)augma_sideband_write(s->fd, &a, sizeof(a));
    (void)augma_sideband_write(s->fd, au->data, au->size);
    for (size_t i = 0; i < au->subtitle_resource_count; i++) {
        const aribtlv_subtitle_resource *r = &au->subtitle_resources[i];
        AugmaSbResource sr = { r->subsample_number, r->data_type, (uint32_t)r->size };
        (void)augma_sideband_write(s->fd, &sr, sizeof(sr));
        (void)augma_sideband_write(s->fd, r->data, r->size);
    }
}

static void file_event(void *ctx, aribtlv_file_action action, uint32_t context,
                       uint16_t component, const char *path, const char *mime,
                       const uint8_t *data, size_t size)
{
    struct tlv_sideband *s = ctx;
    if (!s->feed) return;
    if (action == ARIBTLV_FILES_RESET) {
        augma_feed_reset(s->feed, true);
        return;
    }
    uint32_t type = action == ARIBTLV_FILE_PUT ? AUGMA_SB_FILE :
        action == ARIBTLV_APP_ENTRY ? AUGMA_SB_APP_ENTRY :
        action == ARIBTLV_DIR_READY ? AUGMA_SB_DIR_READY :
        action == ARIBTLV_DIR_REMOVE ? AUGMA_SB_DIR_REMOVE : AUGMA_SB_FILE_REMOVED;
    augma_feed_push_file(s->feed, type, context, component, path, mime, data, size);
}

struct tlv_sideband *tlv_sideband_create(int fd, AugmaFeed *feed)
{
    struct tlv_sideband *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    pthread_mutex_init(&s->mu, NULL);
    s->fd = fd;
    s->feed = feed;
    aribtlv_config cfg;
    aribtlv_config_init(&cfg);
    cfg.collect_application_resources = feed != NULL;
    aribtlv_callbacks cbs;
    aribtlv_callbacks_init(&cbs);
    cbs.on_track = track;
    cbs.on_track_removed = removed;
    cbs.on_transport_ntp_clock = ntp;
    cbs.on_access_unit = au;
    s->demux = aribtlv_demuxer_create(&cfg, &cbs, s);
    if (!s->demux) { pthread_mutex_destroy(&s->mu); free(s); return NULL; }
    if (feed) aribtlv_demuxer_set_file_callback(s->demux, file_event);
    return s;
}
void tlv_sideband_feed(struct tlv_sideband *s, const uint8_t *data, size_t size)
{
    pthread_mutex_lock(&s->mu);
    int reset = s->reset_pending;
    uint16_t sid = s->reset_service;
    s->reset_pending = 0;
    if (reset) s->audio_count = 0;
    pthread_mutex_unlock(&s->mu);
    if (reset) {
        if (s->fd >= 0) {
            AugmaSidebandHdr h = {AUGMA_SB_RESET, sizeof(sid)};
            (void)augma_sideband_write(s->fd, &h, sizeof(h));
            (void)augma_sideband_write(s->fd, &sid, sizeof(sid));
        }
        aribtlv_demuxer_reset(s->demux);
        s->scan_len = 0;
    }
    scan_tlv_scrambling(s, data, size);
    aribtlv_demuxer_push(s->demux, data, size);
}
void tlv_sideband_catch_up(struct tlv_sideband *s, unsigned service_id)
{
    pthread_mutex_lock(&s->mu);
    s->reset_service = (uint16_t)service_id;
    s->reset_pending = 1;
    pthread_mutex_unlock(&s->mu);
}
void tlv_sideband_scrambling(struct tlv_sideband *s, uint64_t *scrambled_pkts, uint64_t *clear_pkts)
{
    if (!s) {
        if (scrambled_pkts) *scrambled_pkts = 0;
        if (clear_pkts) *clear_pkts = 0;
        return;
    }
    pthread_mutex_lock(&s->mu);
    if (scrambled_pkts) *scrambled_pkts = s->av_scrambled_pkts;
    if (clear_pkts) *clear_pkts = s->av_clear_pkts;
    pthread_mutex_unlock(&s->mu);
}
int tlv_sideband_first_audio_dual(struct tlv_sideband *s)
{
    int dual = -1;
    tlv_sideband_audio(s, 0, NULL, &dual);
    return dual;
}
int tlv_sideband_audio(struct tlv_sideband *s, int index, uint16_t *packet_id, int *dual)
{
    pthread_mutex_lock(&s->mu);
    int count = s->audio_count;
    if (index >= 0 && index < count) {
        if (packet_id) *packet_id = s->audio[index].packet;
        if (dual) *dual = s->audio[index].dual;
    }
    pthread_mutex_unlock(&s->mu);
    return count;
}
void tlv_sideband_destroy(struct tlv_sideband *s)
{
    if (!s) return;
    aribtlv_demuxer_flush(s->demux);
    aribtlv_demuxer_destroy(s->demux);
    free(s->scan_buf);
    pthread_mutex_destroy(&s->mu);
    free(s);
}
