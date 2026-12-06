#pragma once
#include <mpv/client.h>
struct renderer;
struct recording_timeline { void *ctx; double (*duration)(void *); double (*position)(void *); void (*seek)(void *, double); };
struct renderer *render_create(mpv_handle *mpv);
void render_set_timeline(struct renderer *, const struct recording_timeline *);
int render_dispatch(struct renderer *r, int timeout_ms);
void render_rect(struct renderer *r, int x, int y, int w, int h, int cw, int ch);
void render_set_hidden(struct renderer *r, int hidden);
void render_destroy(struct renderer *r);
