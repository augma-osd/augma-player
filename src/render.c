#include "render.h"
#include "render_desktop.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include <wayland-client.h>
#include <wayland-egl.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <mpv/render_gl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>

struct renderer {
    struct desktop_renderer *desktop;
    struct wl_display *display;
    struct wl_compositor *compositor;
    struct zwlr_layer_shell_v1 *shell;
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer;
    struct wl_egl_window *window;
    EGLDisplay egl;
    EGLContext context;
    EGLSurface egl_surface;
    mpv_render_context *mpv;
    int width, height, output_width, output_height, configured;
    int hidden, hidden_dirty;
};

static void global(void *data, struct wl_registry *registry, uint32_t name,
                   const char *interface, uint32_t version)
{
    struct renderer *r = data;
    if (!strcmp(interface, wl_compositor_interface.name))
        r->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, version < 4 ? version : 4);
    else if (!strcmp(interface, zwlr_layer_shell_v1_interface.name))
        r->shell = wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, 1);
}
static void removed(void *data, struct wl_registry *registry, uint32_t name)
{ (void)data; (void)registry; (void)name; }
static const struct wl_registry_listener registry_listener = { global, removed };
static void configure(void *data, struct zwlr_layer_surface_v1 *layer, uint32_t serial, uint32_t w, uint32_t h)
{
    struct renderer *r = data;
    zwlr_layer_surface_v1_ack_configure(layer, serial);
    if (w && h) {
        r->width = w; r->height = h;
        if (!r->output_width) { r->output_width = w; r->output_height = h; }
        if (r->window) wl_egl_window_resize(r->window, w, h, 0, 0);
    }
    r->configured = 1;
}
static void closed(void *data, struct zwlr_layer_surface_v1 *layer)
{ (void)layer; ((struct renderer *)data)->configured = -1; }
static const struct zwlr_layer_surface_v1_listener layer_listener = { configure, closed };
static void *get_proc(void *ctx, const char *name)
{ (void)ctx; return (void *)eglGetProcAddress(name); }

struct renderer *render_create(mpv_handle *mpv)
{
    struct renderer *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    const char *desktop = getenv("AUGMA_PLAYER_DESKTOP");
    if (desktop && !strcmp(desktop, "1")) {
        r->desktop = desktop_create(mpv);
        if (!r->desktop) { free(r); return NULL; }
        return r;
    }
    r->display = wl_display_connect(NULL);
    if (!r->display) goto fail;
    struct wl_registry *registry = wl_display_get_registry(r->display);
    wl_registry_add_listener(registry, &registry_listener, r);
    wl_display_roundtrip(r->display);
    wl_registry_destroy(registry);
    if (!r->compositor || !r->shell) goto fail;
    r->surface = wl_compositor_create_surface(r->compositor);
    r->layer = zwlr_layer_shell_v1_get_layer_surface(r->shell, r->surface, NULL,
        ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "augma-player");
    zwlr_layer_surface_v1_add_listener(r->layer, &layer_listener, r);
    zwlr_layer_surface_v1_set_anchor(r->layer, 15);
    zwlr_layer_surface_v1_set_size(r->layer, 0, 0);
    wl_surface_commit(r->surface);
    while (!r->configured && wl_display_dispatch(r->display) >= 0) {}
    if (r->configured != 1 || !r->width || !r->height) goto fail;
    r->egl = eglGetDisplay((EGLNativeDisplayType)r->display);
    if (!eglInitialize(r->egl, NULL, NULL)) goto fail;
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint attrs[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                       EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE };
    EGLConfig config; EGLint count;
    if (!eglChooseConfig(r->egl, attrs, &config, 1, &count) || !count) goto fail;
    EGLint ctxattrs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    r->context = eglCreateContext(r->egl, config, EGL_NO_CONTEXT, ctxattrs);
    r->window = wl_egl_window_create(r->surface, r->width, r->height);
    r->egl_surface = eglCreateWindowSurface(r->egl, config, (EGLNativeWindowType)r->window, NULL);
    if (!eglMakeCurrent(r->egl, r->egl_surface, r->egl_surface, r->context)) goto fail;
    mpv_opengl_init_params gl = { .get_proc_address = get_proc };
    mpv_render_param params[] = { { MPV_RENDER_PARAM_API_TYPE, MPV_RENDER_API_TYPE_OPENGL },
                                  { MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl }, { 0 } };
    if (mpv_render_context_create(&r->mpv, mpv, params) < 0) goto fail;
    return r;
fail:
    render_destroy(r); return NULL;
}

int render_dispatch(struct renderer *r, int timeout_ms)
{
    if (r->desktop) return desktop_dispatch(r->desktop, timeout_ms);
    if (wl_display_dispatch_pending(r->display) < 0 || r->configured < 0) return -1;
    wl_display_flush(r->display);
    struct pollfd fd = { .fd = wl_display_get_fd(r->display), .events = POLLIN };
    if (poll(&fd, 1, timeout_ms) > 0 && wl_display_dispatch(r->display) < 0) return -1;
    int updated = (mpv_render_context_update(r->mpv) & MPV_RENDER_UPDATE_FRAME) != 0;
    if (!updated && !r->hidden_dirty) return 0;
    mpv_render_frame_info info = {0};
    if (updated) {
        mpv_render_param query = { MPV_RENDER_PARAM_NEXT_FRAME_INFO, &info };
        if (mpv_render_context_get_info(r->mpv, query) < 0) return -1;
    }
    if (r->hidden) {
        if (updated) {
            int skip = 1;
            mpv_opengl_fbo fbo = { .fbo = 0, .w = r->width, .h = r->height };
            mpv_render_param params[] = { { MPV_RENDER_PARAM_OPENGL_FBO, &fbo },
                                           { MPV_RENDER_PARAM_SKIP_RENDERING, &skip }, { 0 } };
            mpv_render_context_render(r->mpv, params);
        }
        if (r->hidden_dirty || updated) {
            glViewport(0, 0, r->width, r->height);
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            if (!eglSwapBuffers(r->egl, r->egl_surface)) return -1;
            r->hidden_dirty = 0;
        }
        if (updated) mpv_render_context_report_swap(r->mpv);
        return updated && (info.flags & MPV_RENDER_FRAME_INFO_PRESENT) &&
               !(info.flags & (MPV_RENDER_FRAME_INFO_REDRAW | MPV_RENDER_FRAME_INFO_REPEAT));
    }
    r->hidden_dirty = 0;
    mpv_opengl_fbo fbo = { .fbo = 0, .w = r->width, .h = r->height };
    int flip = 1;
    mpv_render_param params[] = { { MPV_RENDER_PARAM_OPENGL_FBO, &fbo },
                                   { MPV_RENDER_PARAM_FLIP_Y, &flip }, { 0 } };
    mpv_render_context_render(r->mpv, params);
    if (!eglSwapBuffers(r->egl, r->egl_surface)) return -1;
    mpv_render_context_report_swap(r->mpv);
    return updated && (info.flags & MPV_RENDER_FRAME_INFO_PRESENT) &&
           !(info.flags & (MPV_RENDER_FRAME_INFO_REDRAW | MPV_RENDER_FRAME_INFO_REPEAT));
}
void render_set_timeline(struct renderer *r, const struct recording_timeline *timeline)
{
    if (r->desktop) desktop_set_timeline(r->desktop, timeline);
}
void render_rect(struct renderer *r, int x, int y, int w, int h, int cw, int ch)
{
    if (r->desktop) return;
    if (w <= 0 || h <= 0 || cw <= 0 || ch <= 0) {
        zwlr_layer_surface_v1_set_anchor(r->layer, 15);
        zwlr_layer_surface_v1_set_margin(r->layer, 0, 0, 0, 0);
        zwlr_layer_surface_v1_set_size(r->layer, 0, 0);
    } else {
        zwlr_layer_surface_v1_set_anchor(r->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
        zwlr_layer_surface_v1_set_margin(r->layer, y * r->output_height / ch, 0, 0, x * r->output_width / cw);
        zwlr_layer_surface_v1_set_size(r->layer, w * r->output_width / cw, h * r->output_height / ch);
    }
    wl_surface_commit(r->surface);
}
void render_set_hidden(struct renderer *r, int hidden)
{
    if (!r || r->desktop) return;
    int h = hidden ? 1 : 0;
    if (r->hidden != h) {
        r->hidden = h;
        r->hidden_dirty = 1;
    }
}
void render_destroy(struct renderer *r)
{
    if (!r) return;
    if (r->desktop) { desktop_destroy(r->desktop); free(r); return; }
    if (r->mpv) mpv_render_context_free(r->mpv);
    if (r->egl) {
        eglMakeCurrent(r->egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (r->egl_surface) eglDestroySurface(r->egl, r->egl_surface);
        if (r->context) eglDestroyContext(r->egl, r->context);
        eglTerminate(r->egl);
    }
    if (r->window) wl_egl_window_destroy(r->window);
    if (r->layer) zwlr_layer_surface_v1_destroy(r->layer);
    if (r->surface) wl_surface_destroy(r->surface);
    if (r->shell) zwlr_layer_shell_v1_destroy(r->shell);
    if (r->compositor) wl_compositor_destroy(r->compositor);
    if (r->display) wl_display_disconnect(r->display);
    free(r);
}
