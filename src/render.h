#pragma once
#include <mpv/client.h>
struct renderer;
struct renderer *render_create(mpv_handle *mpv);
int render_dispatch(struct renderer *r, int timeout_ms);
void render_rect(struct renderer *r, int x, int y, int w, int h, int cw, int ch);
void render_destroy(struct renderer *r);
