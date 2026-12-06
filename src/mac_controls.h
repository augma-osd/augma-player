#pragma once
#import <AppKit/AppKit.h>
#include <mpv/client.h>
#include "render.h"
void mac_controls_attach(NSWindow *window, NSView *video, mpv_handle *mpv);
void mac_controls_set_timeline(NSWindow *window, const struct recording_timeline *timeline);
void mac_controls_detach(NSWindow *window);
