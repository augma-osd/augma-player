#include "render_desktop.h"
#include "render.h"
#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>
#include <mpv/render_gl.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

struct desktop_renderer {
    SDL_Window *window;
    SDL_GLContext gl;
    mpv_render_context *mpv;
    mpv_handle *player;
    int video_width, video_height, sized;
    Uint32 show_until;
    int overlay_visible;
    int dragging;
    struct recording_timeline timeline;
};
static SDL_HitTestResult hit_test(SDL_Window *window, const SDL_Point *point, void *data)
{
    (void)data;
    int w, h;
    SDL_GetWindowSize(window, &w, &h);
    if (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP) return SDL_HITTEST_NORMAL;
    if (point->x < 8 || point->y < 8 || point->x >= w - 8 || point->y >= h - 8)
        return SDL_HITTEST_NORMAL;
    if (point->y >= h - 55)
        return SDL_HITTEST_NORMAL;
    return SDL_HITTEST_DRAGGABLE;
}
void desktop_set_timeline(struct desktop_renderer *r, const struct recording_timeline *timeline)
{
    r->timeline = *timeline;
}
static void box(int x, int y, int w, int h, float red, float green, float blue)
{
    glScissor(x, y, w, h);
    glClearColor(red, green, blue, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}
static void seek_at(struct desktop_renderer *r, int x, int width)
{
    int span = width - 360;
    if (span <= 0) return;
    double f = (double)(x - 135) / span;
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    double duration;
    if (r->timeline.seek) {
        duration = r->timeline.duration(r->timeline.ctx);
        if (duration > 0) r->timeline.seek(r->timeline.ctx, duration * f);
    } else if (mpv_get_property(r->player, "duration", MPV_FORMAT_DOUBLE, &duration) >= 0 && duration > 0) {
        char pos[48]; snprintf(pos, sizeof(pos), "%.6f", duration * f);
        const char *cmd[] = {"seek", pos, "absolute", NULL};
        mpv_command_async(r->player, 0, cmd);
    }
}
static void digit(int x, int y, int n, float sx, float sy)
{
    static const unsigned segments[] = {63,6,91,79,102,109,125,7,127,111};
    unsigned s = segments[n];
    int ax[] = {1,7,7,1,0,0,1}, ay[] = {13,7,0,0,0,7,7};
    int aw[] = {6,2,2,6,2,2,6}, ah[] = {2,6,6,2,6,6,2};
    for (int i = 0; i < 7; i++) if (s & (1u << i))
        box(x+(int)(ax[i]*sx), y+(int)(ay[i]*sy), (int)(aw[i]*sx), (int)(ah[i]*sy), 1, 1, 1);
}
static void clock_text(int x, int y, double seconds, float sx, float sy)
{
    int t = seconds > 0 ? (int)seconds : 0;
    int v[] = {(t/3600)%10,(t/600)%6,(t/60)%10,(t/10)%6,t%10};
    for (int i=0; i<5; i++) {
        digit(x+(int)(i*11*sx), y, v[i], sx, sy);
        if (i == 0 || i == 2) {
            int cx=x+(int)((i*11+9)*sx);
            box(cx,y+(int)(4*sy),(int)(2*sx),(int)(2*sy),1,1,1);
            box(cx,y+(int)(10*sy),(int)(2*sx),(int)(2*sy),1,1,1);
        }
    }
}
static void *get_proc(void *ctx, const char *name)
{
    (void)ctx;
    return SDL_GL_GetProcAddress(name);
}
struct desktop_renderer *desktop_create(mpv_handle *mpv)
{
    struct desktop_renderer *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    r->player = mpv;
    if (SDL_Init(SDL_INIT_VIDEO) < 0) goto fail;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    r->window = SDL_CreateWindow("augma-player", SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED, 960, 540, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE |
        SDL_WINDOW_ALLOW_HIGHDPI);
    if (!r->window) goto fail;
    SDL_SetWindowMinimumSize(r->window, 480, 270);
    SDL_SetWindowHitTest(r->window, hit_test, r);
    r->gl = SDL_GL_CreateContext(r->window);
    if (!r->gl) goto fail;
    mpv_opengl_init_params gl = { .get_proc_address = get_proc };
    mpv_render_param params[] = {{ MPV_RENDER_PARAM_API_TYPE, MPV_RENDER_API_TYPE_OPENGL },
        { MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl }, { 0 }};
    if (mpv_render_context_create(&r->mpv, mpv, params) < 0) goto fail;
    return r;
fail:
    desktop_destroy(r);
    return NULL;
}
int desktop_dispatch(struct desktop_renderer *r, int timeout_ms)
{
    SDL_Event event;
    int redraw = 0;
    if (SDL_WaitEventTimeout(&event, timeout_ms)) {
        do {
            if (event.type == SDL_QUIT) return -2;
            if (event.type == SDL_MOUSEMOTION) {
                r->show_until = SDL_GetTicks() + 3000;
                redraw = 1;
                char x[24], y[24];
                int ww, wh, dw, dh;
                SDL_GetWindowSize(r->window, &ww, &wh);
                if (r->dragging == 1) seek_at(r, event.motion.x, ww);
                if (r->dragging == 2) {
                    double volume = (event.motion.x - (ww - 125)) * 100.0 / 60.0;
                    if (volume < 0) volume = 0;
                    if (volume > 100) volume = 100;
                    mpv_set_property_async(r->player, 0, "volume", MPV_FORMAT_DOUBLE, &volume);
                }
                SDL_GL_GetDrawableSize(r->window, &dw, &dh);
                snprintf(x, sizeof(x), "%d", event.motion.x * dw / ww);
                snprintf(y, sizeof(y), "%d", event.motion.y * dh / wh);
                const char *cmd[] = {"mouse", x, y, NULL};
                mpv_command_async(r->player, 0, cmd);
            } else if (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) {
                int ww, wh;
                SDL_GetWindowSize(r->window, &ww, &wh);
                if (event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT && r->dragging) {
                    r->dragging = 0; redraw = 1; continue;
                }
                if (event.button.button == SDL_BUTTON_LEFT && event.button.y >= wh - 55 &&
                    SDL_GetTicks() < r->show_until) {
                    if (event.type == SDL_MOUSEBUTTONDOWN) {
                        int x = event.button.x;
                        if (x < 55) {
                            const char *cmd[] = {"cycle", "pause", NULL};
                            mpv_command_async(r->player, 0, cmd);
                        } else if (x > ww - 55) {
                            Uint32 flags = SDL_GetWindowFlags(r->window);
                            SDL_SetWindowFullscreen(r->window, flags & SDL_WINDOW_FULLSCREEN_DESKTOP ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
                        } else if (x > ww - 65) {
                            const char *cmd[] = {"cycle", "mute", NULL};
                            mpv_command_async(r->player, 0, cmd);
                        } else if (x >= ww - 125) {
                            r->dragging = 2;
                            double volume = (x - (ww - 125)) * 100.0 / 60.0;
                            mpv_set_property_async(r->player, 0, "volume", MPV_FORMAT_DOUBLE, &volume);
                        } else if (x >= 135 && x <= ww - 225) {
                            r->dragging = 1; seek_at(r, x, ww);
                        }
                    }
                    r->show_until = SDL_GetTicks() + 3000;
                    redraw = 1;
                    continue;
                }
                const char *button = event.button.button == SDL_BUTTON_LEFT ? "MBTN_LEFT" :
                    event.button.button == SDL_BUTTON_RIGHT ? "MBTN_RIGHT" :
                    event.button.button == SDL_BUTTON_MIDDLE ? "MBTN_MID" : NULL;
                if (button) {
                    const char *cmd[] = {event.type == SDL_MOUSEBUTTONDOWN ? "keydown" : "keyup", button, NULL};
                    mpv_command_async(r->player, 0, cmd);
                }
            } else if (event.type == SDL_MOUSEWHEEL) {
                const char *cmd[] = {"keypress", event.wheel.y > 0 ? "WHEEL_UP" : "WHEEL_DOWN", NULL};
                if (event.wheel.y) mpv_command_async(r->player, 0, cmd);
            } else if (event.type == SDL_KEYDOWN && !event.key.repeat) {
                const char *key = SDL_GetKeyName(event.key.keysym.sym);
                char name[64];
                snprintf(name, sizeof(name), "%s", key);
                if (!strcmp(name, "Space")) strcpy(name, "SPACE");
                else if (!strcmp(name, "Left")) strcpy(name, "LEFT");
                else if (!strcmp(name, "Right")) strcpy(name, "RIGHT");
                else if (!strcmp(name, "Up")) strcpy(name, "UP");
                else if (!strcmp(name, "Down")) strcpy(name, "DOWN");
                const char *cmd[] = {"keypress", name, NULL};
                mpv_command_async(r->player, 0, cmd);
            } else if (event.type == SDL_WINDOWEVENT &&
                       event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED &&
                       r->video_width && r->video_height &&
                       !(SDL_GetWindowFlags(r->window) & SDL_WINDOW_FULLSCREEN_DESKTOP)) {
                int h = (int)((long long)event.window.data1 * r->video_height / r->video_width);
                if (h != event.window.data2) SDL_SetWindowSize(r->window, event.window.data1, h);
            }
        } while (SDL_PollEvent(&event));
    }
    if (!r->sized) {
        int64_t w = 0, h = 0;
        if (mpv_get_property(r->player, "video-params/dw", MPV_FORMAT_INT64, &w) >= 0 &&
            mpv_get_property(r->player, "video-params/dh", MPV_FORMAT_INT64, &h) >= 0 && w > 0 && h > 0) {
            SDL_Rect bounds;
            if (SDL_GetDisplayUsableBounds(SDL_GetWindowDisplayIndex(r->window), &bounds) == 0) {
                double scale = 1.0;
                if (w > bounds.w) scale = (double)bounds.w / w;
                if (h * scale > bounds.h) scale = (double)bounds.h / h;
                r->video_width = (int)w;
                r->video_height = (int)h;
                SDL_SetWindowSize(r->window, (int)(w * scale), (int)(h * scale));
                SDL_SetWindowPosition(r->window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
                r->sized = 1;
            }
        }
    }
    int visible = SDL_GetTicks() < r->show_until;
    if (visible != r->overlay_visible) { r->overlay_visible = visible; redraw = 1; }
    int updated = mpv_render_context_update(r->mpv) & MPV_RENDER_UPDATE_FRAME;
    if (!updated && !redraw) return 0;
    mpv_render_frame_info info = {0};
    mpv_render_param query = { MPV_RENDER_PARAM_NEXT_FRAME_INFO, &info };
    if (mpv_render_context_get_info(r->mpv, query) < 0) return -1;
    int w, h, flip = 1;
    SDL_GL_GetDrawableSize(r->window, &w, &h);
    mpv_opengl_fbo fbo = { .fbo = 0, .w = w, .h = h };
    mpv_render_param params[] = {{ MPV_RENDER_PARAM_OPENGL_FBO, &fbo },
        { MPV_RENDER_PARAM_FLIP_Y, &flip }, { 0 }};
    mpv_render_context_render(r->mpv, params);
    if ((SDL_GetTicks() < r->show_until || r->dragging) && w > 360 && h > 55) {
        int ww, wh;
        SDL_GetWindowSize(r->window, &ww, &wh);
        float sx = (float)w / ww, sy = (float)h / wh;
        int bar = (int)(55 * sy), left = (int)(135 * sx), right = (int)(225 * sx);
        glEnable(GL_SCISSOR_TEST);
        box(0, 0, w, bar, 0.08, 0.08, 0.08);
        int paused = 0;
        mpv_get_property(r->player, "pause", MPV_FORMAT_FLAG, &paused);
        if (paused) {
            box((int)(18*sx), (int)(17*sy), (int)(6*sx), (int)(21*sy), 1, 1, 1);
            box((int)(24*sx), (int)(21*sy), (int)(6*sx), (int)(13*sy), 1, 1, 1);
        } else {
            box((int)(18*sx), (int)(17*sy), (int)(5*sx), (int)(21*sy), 1, 1, 1);
            box((int)(27*sx), (int)(17*sy), (int)(5*sx), (int)(21*sy), 1, 1, 1);
        }
        box(left, bar/2, w-left-right, (int)(3*sy), .4, .4, .4);
        double pos, duration;
        int have_time;
        if (r->timeline.seek) {
            pos = r->timeline.position(r->timeline.ctx);
            duration = r->timeline.duration(r->timeline.ctx);
            have_time = 1;
        } else {
            have_time = mpv_get_property(r->player, "time-pos", MPV_FORMAT_DOUBLE, &pos) >= 0 &&
                mpv_get_property(r->player, "duration", MPV_FORMAT_DOUBLE, &duration) >= 0;
        }
        if (have_time && duration > 0) {
            double fraction = pos / duration;
            if (fraction < 0) fraction = 0;
            if (fraction > 1) fraction = 1;
            box(left, bar/2, (int)((w-left-right)*fraction), (int)(3*sy), 1, 1, 1);
        }
        clock_text((int)(65*sx), (int)(20*sy), have_time ? pos : 0, sx, sy);
        clock_text(w-(int)(215*sx), (int)(20*sy), have_time ? duration : 0, sx, sy);
        double volume = 0;
        mpv_get_property(r->player, "volume", MPV_FORMAT_DOUBLE, &volume);
        if (volume < 0) volume = 0;
        if (volume > 100) volume = 100;
        box(w-(int)(125*sx), bar/2, (int)(60*sx), (int)(3*sy), .4, .4, .4);
        box(w-(int)(125*sx), bar/2, (int)(60*sx*volume/100), (int)(3*sy), 1, 1, 1);
        box(w-(int)(36*sx), (int)(16*sy), (int)(18*sx), (int)(3*sy), 1, 1, 1);
        box(w-(int)(36*sx), (int)(36*sy), (int)(18*sx), (int)(3*sy), 1, 1, 1);
        glDisable(GL_SCISSOR_TEST);
    }
    SDL_GL_SwapWindow(r->window);
    mpv_render_context_report_swap(r->mpv);
    return updated && (info.flags & MPV_RENDER_FRAME_INFO_PRESENT) &&
        !(info.flags & (MPV_RENDER_FRAME_INFO_REDRAW | MPV_RENDER_FRAME_INFO_REPEAT));
}
void desktop_destroy(struct desktop_renderer *r)
{
    if (!r) return;
    if (r->mpv) mpv_render_context_free(r->mpv);
    if (r->gl) SDL_GL_DeleteContext(r->gl);
    if (r->window) SDL_DestroyWindow(r->window);
    SDL_Quit();
    free(r);
}
