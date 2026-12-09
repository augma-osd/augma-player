#import <Cocoa/Cocoa.h>
#import <OpenGL/gl3.h>
#include <dlfcn.h>
#include <mpv/render_gl.h>
#include "render.h"
#include "mac_controls.h"

@interface DesktopVideoView : NSOpenGLView
@end
@implementation DesktopVideoView
- (void)mouseDown:(NSEvent *)event {
    if (event.clickCount == 2) {
        [self.window toggleFullScreen:nil];
        return;
    }
    if (!(self.window.styleMask & NSWindowStyleMaskFullScreen))
        [self.window performWindowDragWithEvent:event];
}
@end

@interface PlayerWindowDelegate : NSObject <NSWindowDelegate>
@property(nonatomic, assign) BOOL closed;
@end
@implementation PlayerWindowDelegate
- (void)windowWillClose:(NSNotification *)notification
{
    (void)notification;
    self.closed = YES;
}
@end

struct renderer {
    NSWindow *window;
    NSOpenGLView *view;
    mpv_render_context *mpv;
    mpv_handle *player;
    PlayerWindowDelegate *delegate;
    BOOL desktop;
    BOOL sized;
    BOOL hidden;
    BOOL hidden_dirty;
    NSTimeInterval lightsUntil;
    int64_t width, height;
};

static void *get_proc(void *ctx, const char *name)
{
    (void)ctx;
    static void *gl;
    if (!gl) gl = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_LAZY);
    return dlsym(gl, name);
}

struct renderer *render_create(mpv_handle *mpv)
{
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    NSScreen *screen = [NSScreen mainScreen];
    if (!screen) return NULL;
    struct renderer *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    BOOL desktop = getenv("AUGMA_PLAYER_DESKTOP") != NULL;
    r->desktop = desktop;
    r->player = mpv;
    NSRect frame = desktop ? [screen visibleFrame] : [screen frame];
    if (desktop) {
        r->lightsUntil = NSProcessInfo.processInfo.systemUptime + 1.4;
        frame.size.width = MIN(frame.size.width, 960);
        frame.size.height = MIN(frame.size.height, 540);
        frame.origin.x += ([screen visibleFrame].size.width - frame.size.width) / 2;
        frame.origin.y += ([screen visibleFrame].size.height - frame.size.height) / 2;
    }
    NSWindowStyleMask style = desktop
        ? (NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
           NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable |
           NSWindowStyleMaskFullSizeContentView)
        : NSWindowStyleMaskBorderless;
    r->window = [[NSWindow alloc] initWithContentRect:frame
        styleMask:style backing:NSBackingStoreBuffered defer:NO];
    NSOpenGLPixelFormatAttribute attributes[] = {
        NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersion3_2Core,
        NSOpenGLPFADoubleBuffer, NSOpenGLPFAColorSize, 24, 0
    };
    NSOpenGLPixelFormat *format = [[NSOpenGLPixelFormat alloc] initWithAttributes:attributes];
    Class videoClass = desktop ? DesktopVideoView.class : NSOpenGLView.class;
    r->view = [[videoClass alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)
                                      pixelFormat:format];
    [format release];
    if (!r->window || !r->view) { render_destroy(r); return NULL; }
    [r->view setWantsBestResolutionOpenGLSurface:YES];
    [r->window setContentView:r->view];
    [r->window setReleasedWhenClosed:NO];
    if (desktop) {
        [r->window setTitleVisibility:NSWindowTitleHidden];
        [r->window setTitlebarAppearsTransparent:YES];
        [r->window setBackgroundColor:[NSColor blackColor]];
        [r->window setCollectionBehavior:NSWindowCollectionBehaviorFullScreenPrimary];
        r->delegate = [[PlayerWindowDelegate alloc] init];
        [r->window setDelegate:r->delegate];
        mac_controls_attach(r->window, r->view, mpv);
    }
    if (!desktop) [r->window makeKeyAndOrderFront:nil];
    [[r->view openGLContext] makeCurrentContext];
    GLint swap = 1;
    [[r->view openGLContext] setValues:&swap forParameter:NSOpenGLContextParameterSwapInterval];
    mpv_opengl_init_params gl = { .get_proc_address = get_proc };
    mpv_render_param params[] = {
        { MPV_RENDER_PARAM_API_TYPE, MPV_RENDER_API_TYPE_OPENGL },
        { MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl }, { 0 }
    };
    if (mpv_render_context_create(&r->mpv, mpv, params) < 0) {
        render_destroy(r); return NULL;
    }
    return r;
}

void render_set_timeline(struct renderer *r, const struct recording_timeline *timeline)
{
    if (r->desktop) mac_controls_set_timeline(r->window, timeline);
}

int render_dispatch(struct renderer *r, int timeout_ms)
{
    @autoreleasepool {
        NSDate *until = [NSDate dateWithTimeIntervalSinceNow:timeout_ms / 1000.0];
        NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until
            inMode:NSDefaultRunLoopMode dequeue:YES];
        if (event) [NSApp sendEvent:event];
        if (r->desktop && r->delegate.closed) return -2;
        if (r->desktop) {
            NSPoint mouse = r->window.mouseLocationOutsideOfEventStream;
            CGFloat height = r->view.bounds.size.height;
            NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
            if (mouse.x >= 0 && mouse.x <= 112 && mouse.y >= height - 48 && mouse.y <= height)
                r->lightsUntil = now + 1.4;
            for (NSWindowButton type = NSWindowCloseButton; type <= NSWindowZoomButton; ++type) {
                NSButton *button = [r->window standardWindowButton:type];
                button.hidden = now >= r->lightsUntil;
            }
            int64_t w = 0, h = 0;
            if (mpv_get_property(r->player, "dwidth", MPV_FORMAT_INT64, &w) >= 0 &&
                mpv_get_property(r->player, "dheight", MPV_FORMAT_INT64, &h) >= 0 &&
                w > 0 && h > 0 && (w != r->width || h != r->height)) {
                BOOL ratioChanged = r->sized && (double)r->width * h != (double)w * r->height;
                r->width = w; r->height = h;
                CGFloat ratio = (CGFloat)w / h;
                [r->window setContentAspectRatio:NSMakeSize(w, h)];
                CGFloat minw = MAX(480.0, 270.0 * ratio);
                [r->window setContentMinSize:NSMakeSize(minw, minw / ratio)];
                if (!r->sized || (ratioChanged && !(r->window.styleMask & NSWindowStyleMaskFullScreen))) {
                    NSScreen *display = [r->window screen] ?: NSScreen.mainScreen;
                    NSRect screen = display.visibleFrame;
                    CGFloat naturalWidth = r->sized ? r->view.bounds.size.width : w / display.backingScaleFactor;
                    CGFloat width = MIN(naturalWidth, MIN(screen.size.width, screen.size.height * ratio));
                    CGFloat minimum = MIN(width, minw);
                    [r->window setContentMinSize:NSMakeSize(minimum, minimum / ratio)];
                    NSSize size = NSMakeSize(width, width / ratio);
                    NSRect frame = [r->window frameRectForContentRect:NSMakeRect(0, 0, size.width, size.height)];
                    frame.origin.x = NSMidX(screen) - frame.size.width / 2;
                    frame.origin.y = NSMidY(screen) - frame.size.height / 2;
                    [r->window setFrame:frame display:YES];
                    [r->window makeKeyAndOrderFront:nil];
                    [NSApp activateIgnoringOtherApps:YES];
                    r->sized = YES;
                }
            }
        }
        int updated = (mpv_render_context_update(r->mpv) & MPV_RENDER_UPDATE_FRAME) != 0;
        if (!updated && !r->hidden_dirty) return 0;
        mpv_render_frame_info info = {0};
        if (updated) {
            mpv_render_param query = { MPV_RENDER_PARAM_NEXT_FRAME_INFO, &info };
            if (mpv_render_context_get_info(r->mpv, query) < 0) return -1;
        }
        [[r->view openGLContext] makeCurrentContext];
        [[r->view openGLContext] update];
        NSRect pixels = [r->view convertRectToBacking:[r->view bounds]];
        mpv_opengl_fbo fbo = { .fbo = 0, .w = (int)pixels.size.width, .h = (int)pixels.size.height };
        if (r->hidden) {
            if (updated) {
                int skip = 1;
                mpv_render_param params[] = {
                    { MPV_RENDER_PARAM_OPENGL_FBO, &fbo },
                    { MPV_RENDER_PARAM_SKIP_RENDERING, &skip }, { 0 }
                };
                if (mpv_render_context_render(r->mpv, params) < 0) return -1;
            }
            if (r->hidden_dirty || updated) {
                glViewport(0, 0, fbo.w, fbo.h);
                glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
                glClear(GL_COLOR_BUFFER_BIT);
                [[r->view openGLContext] flushBuffer];
                r->hidden_dirty = NO;
            }
            if (updated) mpv_render_context_report_swap(r->mpv);
            return updated && (info.flags & MPV_RENDER_FRAME_INFO_PRESENT) &&
                !(info.flags & (MPV_RENDER_FRAME_INFO_REDRAW | MPV_RENDER_FRAME_INFO_REPEAT));
        }
        r->hidden_dirty = NO;
        int flip = 1;
        mpv_render_param params[] = {
            { MPV_RENDER_PARAM_OPENGL_FBO, &fbo },
            { MPV_RENDER_PARAM_FLIP_Y, &flip }, { 0 }
        };
        if (mpv_render_context_render(r->mpv, params) < 0) return -1;
        [[r->view openGLContext] flushBuffer];
        mpv_render_context_report_swap(r->mpv);
        return updated && (info.flags & MPV_RENDER_FRAME_INFO_PRESENT) &&
            !(info.flags & (MPV_RENDER_FRAME_INFO_REDRAW | MPV_RENDER_FRAME_INFO_REPEAT));
    }
}

void render_rect(struct renderer *r, int x, int y, int w, int h, int cw, int ch)
{
    if (!r || r->desktop) return;
    NSRect screen = [[r->window screen] frame];
    NSRect rect = screen;
    if (w > 0 && h > 0 && cw > 0 && ch > 0) {
        rect = NSMakeRect(screen.origin.x + screen.size.width * x / cw,
            screen.origin.y + screen.size.height * (ch - y - h) / ch,
            screen.size.width * w / cw, screen.size.height * h / ch);
    }
    [r->window setFrame:rect display:YES];
}

void render_set_hidden(struct renderer *r, int hidden)
{
    if (!r || r->desktop) return;
    BOOL h = hidden ? YES : NO;
    if (r->hidden != h) {
        r->hidden = h;
        r->hidden_dirty = YES;
    }
}

void render_destroy(struct renderer *r)
{
    if (!r) return;
    if (r->desktop && r->window) mac_controls_detach(r->window);
    if (r->mpv) mpv_render_context_free(r->mpv);
    [r->window setDelegate:nil];
    [r->window close];
    [r->delegate release];
    [r->view release];
    [r->window release];
    free(r);
}
