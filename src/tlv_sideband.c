#include "tlv_sideband.h"
#include <augma/protocol/feed.h>
#include <augma/protocol/sideband.h>
#include <aribtlv/aribtlv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct tlv_sideband {
    int fd;
    AugmaFeed *feed;
    aribtlv_demuxer *demux;
};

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
static void track(void *ctx, const aribtlv_track_info *t) { track_event(ctx, t, AUGMA_SB_TLV_TRACK); }
static void removed(void *ctx, const aribtlv_track_info *t) { track_event(ctx, t, AUGMA_SB_TLV_REMOVED); }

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
    if (!s->demux) { free(s); return NULL; }
    if (feed) aribtlv_demuxer_set_file_callback(s->demux, file_event);
    return s;
}
void tlv_sideband_feed(struct tlv_sideband *s, const uint8_t *data, size_t size)
{ aribtlv_demuxer_push(s->demux, data, size); }
void tlv_sideband_destroy(struct tlv_sideband *s)
{
    if (!s) return;
    aribtlv_demuxer_flush(s->demux);
    aribtlv_demuxer_destroy(s->demux);
    free(s);
}
