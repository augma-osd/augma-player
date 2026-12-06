#pragma once
#include <mpv/client.h>
struct desktop_renderer;
struct recording_timeline;
struct desktop_renderer *desktop_create(mpv_handle *);
int desktop_dispatch(struct desktop_renderer *, int);
void desktop_set_timeline(struct desktop_renderer *, const struct recording_timeline *);
void desktop_destroy(struct desktop_renderer *);
