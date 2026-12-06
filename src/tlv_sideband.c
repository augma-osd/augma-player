#include "tlv_sideband.h"
#include "common/databroadcast.h"
#include "common/sideband.h"
#include <aribtlv/aribtlv.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct tlv_sideband {
    int fd;
    struct data_broadcast *db;
    aribtlv_demuxer *demux;
};

static void track_event(struct tlv_sideband *s, const aribtlv_track_info *track, unsigned type)
{
    if (s->fd < 0 || track->kind != ARIBTLV_TRACK_SUBTITLE) return;
    struct sideband_header h = {type, sizeof(struct sideband_track)};
    struct sideband_track t = {.id = track->track_id};
    if (type == SIDEBAND_TLV_TRACK && track->language)
        snprintf(t.language, sizeof(t.language), "%s", track->language);
    sideband_write(s->fd, &h, sizeof(h));
    sideband_write(s->fd, &t, sizeof(t));
}
static void track(void *ctx, const aribtlv_track_info *t) { track_event(ctx, t, SIDEBAND_TLV_TRACK); }
static void removed(void *ctx, const aribtlv_track_info *t) { track_event(ctx, t, SIDEBAND_TLV_REMOVED); }

static void ntp(void *ctx, const aribtlv_transport_ntp_clock *clock)
{
    struct tlv_sideband *s = ctx;
    if (s->fd < 0 || !clock->transmit_time.timescale) return;
    int64_t unix_seconds = clock->transmit_time.value / clock->transmit_time.timescale - INT64_C(2208988800);
    struct sideband_header h = {SIDEBAND_CLOCK, sizeof(unix_seconds)};
    sideband_write(s->fd, &h, sizeof(h));
    sideband_write(s->fd, &unix_seconds, sizeof(unix_seconds));
}

static void au(void *ctx, const aribtlv_access_unit *au)
{
    struct tlv_sideband *s = ctx;
    if (s->fd < 0 || au->codec != ARIBTLV_CODEC_TTML) return;
    struct sideband_au a = {.id=au->track_id, .pts=au->pts.value,
        .timescale=au->pts.timescale, .reference_pts=au->subtitle_reference_start_pts.value,
        .reference_timescale=au->subtitle_reference_start_pts.timescale,
        .data_size=au->size, .resource_count=au->subtitle_resource_count,
        .discontinuity=au->discontinuity, .has_timing=au->has_subtitle_timing_mode,
        .timing=au->subtitle_timing_mode, .has_operation=au->has_subtitle_operation_mode,
        .operation=au->subtitle_operation_mode, .has_reference=au->has_subtitle_reference_start_pts};
    struct sideband_header h = {SIDEBAND_TLV_AU, sizeof(a) + au->size};
    for (size_t i=0; i<au->subtitle_resource_count; i++)
        h.size += sizeof(struct sideband_resource) + au->subtitle_resources[i].size;
    sideband_write(s->fd, &h, sizeof(h));
    sideband_write(s->fd, &a, sizeof(a));
    sideband_write(s->fd, au->data, au->size);
    for (size_t i=0; i<au->subtitle_resource_count; i++) {
        const aribtlv_subtitle_resource *r = &au->subtitle_resources[i];
        struct sideband_resource sr = {r->subsample_number, r->data_type, r->size};
        sideband_write(s->fd, &sr, sizeof(sr));
        sideband_write(s->fd, r->data, r->size);
    }
}

static void file_event(void *ctx, aribtlv_file_action action, uint32_t context,
                       uint16_t component, const char *path, const char *mime,
                       const uint8_t *data, size_t size)
{
    struct tlv_sideband *s = ctx;
    if (action == ARIBTLV_FILES_RESET) {
        data_broadcast_event(s->db, SIDEBAND_FILES_RESET, NULL, 0);
        return;
    }
    struct sideband_file f = {context, component, strlen(path), strlen(mime), size};
    unsigned type = action == ARIBTLV_FILE_PUT ? SIDEBAND_FILE :
        action == ARIBTLV_APP_ENTRY ? SIDEBAND_APP_ENTRY :
        action == ARIBTLV_DIR_READY ? SIDEBAND_DIR_READY :
        action == ARIBTLV_DIR_REMOVE ? SIDEBAND_DIR_REMOVE : SIDEBAND_FILE_REMOVED;
    size_t total = sizeof(f) + f.path_size + f.mime_size + f.data_size;
    uint8_t *payload = malloc(total);
    memcpy(payload, &f, sizeof(f));
    memcpy(payload + sizeof(f), path, f.path_size);
    memcpy(payload + sizeof(f) + f.path_size, mime, f.mime_size);
    if (size) memcpy(payload + sizeof(f) + f.path_size + f.mime_size, data, size);
    data_broadcast_event(s->db, type, payload, total);
    free(payload);
}

struct tlv_sideband *tlv_sideband_create(int fd, struct data_broadcast *db)
{
    struct tlv_sideband *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->fd = fd; s->db = db;
    aribtlv_config cfg; aribtlv_config_init(&cfg);
    cfg.collect_application_resources = db != NULL;
    aribtlv_callbacks cbs; aribtlv_callbacks_init(&cbs);
    cbs.on_track = track; cbs.on_track_removed = removed;
    cbs.on_transport_ntp_clock = ntp; cbs.on_access_unit = au;
    s->demux = aribtlv_demuxer_create(&cfg, &cbs, s);
    if (!s->demux) { free(s); return NULL; }
    if (db) aribtlv_demuxer_set_file_callback(s->demux, file_event);
    return s;
}
void tlv_sideband_feed(struct tlv_sideband *s, const uint8_t *data, size_t size)
{ aribtlv_demuxer_push(s->demux, data, size); }
void tlv_sideband_destroy(struct tlv_sideband *s)
{ aribtlv_demuxer_flush(s->demux); aribtlv_demuxer_destroy(s->demux); free(s); }
