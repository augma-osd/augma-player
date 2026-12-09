#include "render_desktop.h"
#include "render.h"
#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>
#include <mpv/render_gl.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GL_ARRAY_BUFFER
#define GL_ARRAY_BUFFER 0x8892
#endif
#ifndef GL_ELEMENT_ARRAY_BUFFER
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#endif

typedef void (APIENTRY *pfn_glUseProgram)(GLuint);
typedef void (APIENTRY *pfn_glBindVertexArray)(GLuint);
typedef void (APIENTRY *pfn_glBindBuffer)(GLenum, GLuint);

struct hud_layout {
    int bar_x, bar_y, bar_w, bar_h;
    int seek_x, seek_y, seek_w;
    int mute_x, mute_y, mute_w, mute_h;
    int vol_x, vol_y, vol_w;
    int back_x, back_y, back_w, back_h;
    int play_x, play_y, play_w, play_h;
    int fwd_x, fwd_y, fwd_w, fwd_h;
    int audio_x, audio_y, audio_w, audio_h;
    int fs_x, fs_y, fs_w, fs_h;
};

struct desktop_renderer {
    SDL_Window *window;
    SDL_GLContext gl;
    mpv_render_context *mpv;
    mpv_handle *player;
    pfn_glUseProgram gl_use_program;
    pfn_glBindVertexArray gl_bind_vao;
    pfn_glBindBuffer gl_bind_buffer;
    int video_width, video_height, sized;
    Uint32 show_until;
    Uint32 last_tick;
    float hud_alpha;
    int mouse_x, mouse_y;
    int dragging; /* 0 = none, 1 = seek, 2 = volume */
    char osd_text[48];
    Uint32 osd_until;
    float osd_alpha;
    struct recording_timeline timeline;
};

static int pt_in(int px, int py, int x, int y, int w, int h)
{
    return px >= x && px < x + w && py >= y && py < y + h;
}

static struct hud_layout compute_layout(int ww, int wh)
{
    struct hud_layout l;
    memset(&l, 0, sizeof(l));
    l.bar_w = ww - 32;
    if (l.bar_w > 720) l.bar_w = 720;
    if (l.bar_w < 340) l.bar_w = ww - 16;
    l.bar_h = 74;
    l.bar_x = (ww - l.bar_w) / 2;
    l.bar_y = wh - l.bar_h - 18;

    l.seek_x = l.bar_x + 76;
    l.seek_w = l.bar_w - 152;
    l.seek_y = l.bar_y + 18;

    int row_y = l.bar_y + 34;
    l.mute_x = l.bar_x + 12; l.mute_y = row_y; l.mute_w = 30; l.mute_h = 28;
    l.vol_x = l.bar_x + 48; l.vol_y = row_y + 14; l.vol_w = 82;

    int cx = l.bar_x + l.bar_w / 2;
    l.play_w = 36; l.play_h = 30; l.play_x = cx - l.play_w / 2; l.play_y = row_y - 1;
    l.back_w = 30; l.back_h = 28; l.back_x = l.play_x - 10 - l.back_w; l.back_y = row_y;
    l.fwd_w  = 30; l.fwd_h  = 28; l.fwd_x  = l.play_x + l.play_w + 10; l.fwd_y = row_y;

    l.fs_w = 30; l.fs_h = 28; l.fs_x = l.bar_x + l.bar_w - 12 - l.fs_w; l.fs_y = row_y;
    l.audio_w = 30; l.audio_h = 28; l.audio_x = l.fs_x - 8 - l.audio_w; l.audio_y = row_y;
    return l;
}

static void show_osd(struct desktop_renderer *r, const char *text)
{
    snprintf(r->osd_text, sizeof(r->osd_text), "%s", text);
    r->osd_until = SDL_GetTicks() + 1600;
}

static SDL_HitTestResult hit_test(SDL_Window *window, const SDL_Point *point, void *data)
{
    struct desktop_renderer *r = data;
    int w, h;
    SDL_GetWindowSize(window, &w, &h);
    if (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP) return SDL_HITTEST_NORMAL;
    if (point->x < 8 || point->y < 8 || point->x >= w - 8 || point->y >= h - 8)
        return SDL_HITTEST_NORMAL;
    struct hud_layout l = compute_layout(w, h);
    if (r->hud_alpha > 0.05f && pt_in(point->x, point->y, l.bar_x, l.bar_y, l.bar_w, l.bar_h))
        return SDL_HITTEST_NORMAL;
    return SDL_HITTEST_DRAGGABLE;
}

void desktop_set_timeline(struct desktop_renderer *r, const struct recording_timeline *timeline)
{
    r->timeline = *timeline;
}

static void seek_at(struct desktop_renderer *r, int x, const struct hud_layout *l)
{
    if (l->seek_w <= 0) return;
    double f = (double)(x - l->seek_x) / l->seek_w;
    if (f < 0.0) f = 0.0;
    if (f > 1.0) f = 1.0;
    double duration = 0;
    if (r->timeline.seek) {
        duration = r->timeline.duration(r->timeline.ctx);
        if (duration > 0) r->timeline.seek(r->timeline.ctx, duration * f);
    } else if (mpv_get_property(r->player, "duration", MPV_FORMAT_DOUBLE, &duration) >= 0 && duration > 0) {
        char pos[48];
        snprintf(pos, sizeof(pos), "%.6f", duration * f);
        const char *cmd[] = {"seek", pos, "absolute", NULL};
        mpv_command_async(r->player, 0, cmd);
    }
}

static void skip_by(struct desktop_renderer *r, double delta)
{
    if (r->timeline.seek) {
        double dur = r->timeline.duration(r->timeline.ctx);
        if (dur <= 0) return;
        double pos = r->timeline.position(r->timeline.ctx) + delta;
        if (pos < 0) pos = 0;
        if (pos > dur) pos = dur;
        r->timeline.seek(r->timeline.ctx, pos);
        show_osd(r, delta < 0 ? "-10S" : "+10S");
    } else {
        int seekable = 0;
        mpv_get_property(r->player, "seekable", MPV_FORMAT_FLAG, &seekable);
        if (!seekable) return;
        char arg[32];
        snprintf(arg, sizeof(arg), "%.1f", delta);
        const char *cmd[] = {"seek", arg, "relative", NULL};
        mpv_command_async(r->player, 0, cmd);
        show_osd(r, delta < 0 ? "-10S" : "+10S");
    }
}

static void set_volume_at(struct desktop_renderer *r, int x, const struct hud_layout *l)
{
    double vol = (double)(x - l->vol_x) * 100.0 / l->vol_w;
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    mpv_set_property_async(r->player, 0, "volume", MPV_FORMAT_DOUBLE, &vol);
    if (vol > 0) {
        int muted = 0;
        mpv_set_property_async(r->player, 0, "mute", MPV_FORMAT_FLAG, &muted);
    }
}

static void adjust_volume(struct desktop_renderer *r, double delta)
{
    double vol = 100.0;
    mpv_get_property(r->player, "volume", MPV_FORMAT_DOUBLE, &vol);
    vol += delta;
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    mpv_set_property_async(r->player, 0, "volume", MPV_FORMAT_DOUBLE, &vol);
    if (vol > 0) {
        int muted = 0;
        mpv_set_property_async(r->player, 0, "mute", MPV_FORMAT_FLAG, &muted);
    }
    char buf[32];
    snprintf(buf, sizeof(buf), "VOL %d%%", (int)(vol + 0.5));
    show_osd(r, buf);
}

static void toggle_mute(struct desktop_renderer *r)
{
    int muted = 0;
    mpv_get_property(r->player, "mute", MPV_FORMAT_FLAG, &muted);
    int next = muted ? 0 : 1;
    mpv_set_property_async(r->player, 0, "mute", MPV_FORMAT_FLAG, &next);
    show_osd(r, next ? "MUTED" : "UNMUTED");
}

static void toggle_fullscreen(struct desktop_renderer *r)
{
    Uint32 flags = SDL_GetWindowFlags(r->window);
    SDL_SetWindowFullscreen(r->window, flags & SDL_WINDOW_FULLSCREEN_DESKTOP ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
}

static void cycle_audio(struct desktop_renderer *r)
{
    const char *cmd[] = {"cycle", "audio", NULL};
    mpv_command_async(r->player, 0, cmd);
    show_osd(r, "AUDIO");
}

/* --- OpenGL 2.1 Vector Primitives --- */

static void draw_rect(float x, float y, float w, float h, float cr, float cg, float cb, float ca)
{
    glColor4f(cr, cg, cb, ca);
    glBegin(GL_QUADS);
    glVertex2f(x, y);
    glVertex2f(x + w, y);
    glVertex2f(x + w, y + h);
    glVertex2f(x, y + h);
    glEnd();
}

static void draw_circle(float cx, float cy, float radius, float cr, float cg, float cb, float ca)
{
    const int segs = 16;
    glColor4f(cr, cg, cb, ca);
    glBegin(GL_TRIANGLE_FAN);
    glVertex2f(cx, cy);
    for (int i = 0; i <= segs; ++i) {
        float ang = (float)i * 6.2831853f / segs;
        glVertex2f(cx + cosf(ang) * radius, cy + sinf(ang) * radius);
    }
    glEnd();
}

static void draw_rounded_rect(float x, float y, float w, float h, float rad, float cr, float cg, float cb, float ca)
{
    if (rad > w * 0.5f) rad = w * 0.5f;
    if (rad > h * 0.5f) rad = h * 0.5f;
    const int segs = 6;
    glColor4f(cr, cg, cb, ca);
    glBegin(GL_POLYGON);
    float cx[4] = { x + w - rad, x + w - rad, x + rad, x + rad };
    float cy[4] = { y + rad, y + h - rad, y + h - rad, y + rad };
    float a0[4] = { -1.5707963f, 0.0f, 1.5707963f, 3.1415926f };
    for (int c = 0; c < 4; ++c) {
        for (int i = 0; i <= segs; ++i) {
            float a = a0[c] + (float)i * 1.5707963f / segs;
            glVertex2f(cx[c] + cosf(a) * rad, cy[c] + sinf(a) * rad);
        }
    }
    glEnd();
}

static void draw_rounded_border(float x, float y, float w, float h, float rad, float cr, float cg, float cb, float ca)
{
    if (rad > w * 0.5f) rad = w * 0.5f;
    if (rad > h * 0.5f) rad = h * 0.5f;
    const int segs = 6;
    glColor4f(cr, cg, cb, ca);
    glLineWidth(1.0f);
    glBegin(GL_LINE_LOOP);
    float cx[4] = { x + w - rad, x + w - rad, x + rad, x + rad };
    float cy[4] = { y + rad, y + h - rad, y + h - rad, y + rad };
    float a0[4] = { -1.5707963f, 0.0f, 1.5707963f, 3.1415926f };
    for (int c = 0; c < 4; ++c) {
        for (int i = 0; i <= segs; ++i) {
            float a = a0[c] + (float)i * 1.5707963f / segs;
            glVertex2f(cx[c] + cosf(a) * rad, cy[c] + sinf(a) * rad);
        }
    }
    glEnd();
}

/* Minimal 5x7 pixel font for crisp timestamps & OSD labels */
static void glyph_rows(char c, unsigned char out[7])
{
    static const unsigned char digits[10][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* 0 */
        {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* 1 */
        {0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, /* 2 */
        {0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E}, /* 3 */
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* 4 */
        {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* 5 */
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, /* 6 */
        {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* 7 */
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* 8 */
        {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* 9 */
    };
    memset(out, 0, 7);
    if (c >= '0' && c <= '9') { memcpy(out, digits[c - '0'], 7); return; }
    switch (toupper((unsigned char)c)) {
    case ':': { static const unsigned char g[7]={0x00,0x04,0x04,0x00,0x04,0x04,0x00}; memcpy(out,g,7); break; }
    case '-': { static const unsigned char g[7]={0x00,0x00,0x00,0x1F,0x00,0x00,0x00}; memcpy(out,g,7); break; }
    case '+': { static const unsigned char g[7]={0x00,0x04,0x04,0x1F,0x04,0x04,0x00}; memcpy(out,g,7); break; }
    case '%': { static const unsigned char g[7]={0x19,0x19,0x02,0x04,0x08,0x13,0x13}; memcpy(out,g,7); break; }
    case 'A': { static const unsigned char g[7]={0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}; memcpy(out,g,7); break; }
    case 'D': { static const unsigned char g[7]={0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}; memcpy(out,g,7); break; }
    case 'E': { static const unsigned char g[7]={0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}; memcpy(out,g,7); break; }
    case 'I': { static const unsigned char g[7]={0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}; memcpy(out,g,7); break; }
    case 'L': { static const unsigned char g[7]={0x10,0x10,0x10,0x10,0x10,0x10,0x1F}; memcpy(out,g,7); break; }
    case 'M': { static const unsigned char g[7]={0x11,0x1B,0x15,0x11,0x11,0x11,0x11}; memcpy(out,g,7); break; }
    case 'N': { static const unsigned char g[7]={0x11,0x19,0x15,0x13,0x11,0x11,0x11}; memcpy(out,g,7); break; }
    case 'O': { static const unsigned char g[7]={0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}; memcpy(out,g,7); break; }
    case 'S': { static const unsigned char g[7]={0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}; memcpy(out,g,7); break; }
    case 'T': { static const unsigned char g[7]={0x1F,0x04,0x04,0x04,0x04,0x04,0x04}; memcpy(out,g,7); break; }
    case 'U': { static const unsigned char g[7]={0x11,0x11,0x11,0x11,0x11,0x11,0x0E}; memcpy(out,g,7); break; }
    case 'V': { static const unsigned char g[7]={0x11,0x11,0x11,0x11,0x11,0x0A,0x04}; memcpy(out,g,7); break; }
    default: break;
    }
}

static float measure_text(const char *text, float scale)
{
    size_t len = strlen(text);
    if (!len) return 0.0f;
    return (float)len * 6.0f * scale - scale;
}

static void draw_text(float x, float y, const char *text, float scale, float cr, float cg, float cb, float ca)
{
    glColor4f(cr, cg, cb, ca);
    glBegin(GL_QUADS);
    for (size_t i = 0; text[i]; ++i) {
        unsigned char rows[7];
        glyph_rows(text[i], rows);
        float gx = x + (float)i * 6.0f * scale;
        for (int r = 0; r < 7; ++r) {
            for (int c = 0; c < 5; ++c) {
                if (rows[r] & (1u << (4 - c))) {
                    float px = gx + (float)c * scale;
                    float py = y + (float)r * scale;
                    glVertex2f(px, py);
                    glVertex2f(px + scale, py);
                    glVertex2f(px + scale, py + scale);
                    glVertex2f(px, py + scale);
                }
            }
        }
    }
    glEnd();
}

static void format_time_str(char *buf, size_t n, double seconds, int force_hours)
{
    if (seconds < 0 || !isfinite(seconds)) seconds = 0;
    int t = (int)seconds;
    int h = t / 3600;
    int m = (t % 3600) / 60;
    int s = t % 60;
    if (h > 0 || force_hours) snprintf(buf, n, "%d:%02d:%02d", h, m, s);
    else snprintf(buf, n, "%d:%02d", m, s);
}

static void draw_hover_bg(int hovered, int x, int y, int w, int h, float alpha)
{
    if (hovered) draw_rounded_rect((float)x, (float)y, (float)w, (float)h, 7.0f, 1.0f, 1.0f, 1.0f, 0.14f * alpha);
}

static void draw_play_icon(float cx, float cy, int paused, float alpha)
{
    glColor4f(1.0f, 1.0f, 1.0f, alpha);
    if (paused) {
        glBegin(GL_TRIANGLES);
        glVertex2f(cx - 5.0f, cy - 7.5f);
        glVertex2f(cx - 5.0f, cy + 7.5f);
        glVertex2f(cx + 7.5f, cy);
        glEnd();
    } else {
        draw_rounded_rect(cx - 5.5f, cy - 7.5f, 4.0f, 15.0f, 1.2f, 1.0f, 1.0f, 1.0f, alpha);
        draw_rounded_rect(cx + 1.5f, cy - 7.5f, 4.0f, 15.0f, 1.2f, 1.0f, 1.0f, 1.0f, alpha);
    }
}

static void draw_skip_icon(float cx, float cy, int dir, float alpha)
{
    glColor4f(1.0f, 1.0f, 1.0f, alpha);
    glBegin(GL_TRIANGLES);
    if (dir < 0) {
        glVertex2f(cx, cy - 5.5f); glVertex2f(cx, cy + 5.5f); glVertex2f(cx - 6.5f, cy);
        glVertex2f(cx + 6.5f, cy - 5.5f); glVertex2f(cx + 6.5f, cy + 5.5f); glVertex2f(cx, cy);
    } else {
        glVertex2f(cx - 6.5f, cy - 5.5f); glVertex2f(cx - 6.5f, cy + 5.5f); glVertex2f(cx, cy);
        glVertex2f(cx, cy - 5.5f); glVertex2f(cx, cy + 5.5f); glVertex2f(cx + 6.5f, cy);
    }
    glEnd();
}

static void draw_speaker_icon(float cx, float cy, int muted, float alpha)
{
    float r = muted ? 0.96f : 1.0f, g = muted ? 0.42f : 1.0f, b = muted ? 0.42f : 1.0f;
    draw_rect(cx - 7.0f, cy - 3.0f, 4.0f, 6.0f, r, g, b, alpha);
    glColor4f(r, g, b, alpha);
    glBegin(GL_TRIANGLES);
    glVertex2f(cx - 4.0f, cy - 3.0f);
    glVertex2f(cx - 4.0f, cy + 3.0f);
    glVertex2f(cx + 2.0f, cy - 7.0f);
    glVertex2f(cx - 4.0f, cy + 3.0f);
    glVertex2f(cx + 2.0f, cy + 7.0f);
    glVertex2f(cx + 2.0f, cy - 7.0f);
    glEnd();
    if (muted) {
        glLineWidth(1.8f);
        glBegin(GL_LINES);
        glVertex2f(cx + 4.0f, cy - 4.0f); glVertex2f(cx + 9.0f, cy + 4.0f);
        glVertex2f(cx + 9.0f, cy - 4.0f); glVertex2f(cx + 4.0f, cy + 4.0f);
        glEnd();
    } else {
        draw_rect(cx + 4.5f, cy - 3.5f, 1.8f, 7.0f, 1.0f, 1.0f, 1.0f, 0.85f * alpha);
        draw_rect(cx + 7.5f, cy - 5.5f, 1.8f, 11.0f, 1.0f, 1.0f, 1.0f, 0.65f * alpha);
    }
}

static void draw_audio_icon(float cx, float cy, float alpha)
{
    draw_rounded_rect(cx - 6.5f, cy - 3.0f, 2.6f, 6.0f, 1.0f, 1.0f, 1.0f, 1.0f, alpha);
    draw_rounded_rect(cx - 1.3f, cy - 6.5f, 2.6f, 13.0f, 1.0f, 1.0f, 1.0f, 1.0f, alpha);
    draw_rounded_rect(cx + 3.9f, cy - 4.5f, 2.6f, 9.0f, 1.0f, 1.0f, 1.0f, 1.0f, alpha);
}

static void draw_fullscreen_icon(float cx, float cy, int is_fs, float alpha)
{
    float s = is_fs ? 4.5f : 6.5f;
    float arm = 4.0f;
    glColor4f(1.0f, 1.0f, 1.0f, alpha);
    glLineWidth(1.8f);
    glBegin(GL_LINES);
    /* top-left */
    glVertex2f(cx - s, cy - s); glVertex2f(cx - s + arm, cy - s);
    glVertex2f(cx - s, cy - s); glVertex2f(cx - s, cy - s + arm);
    /* top-right */
    glVertex2f(cx + s, cy - s); glVertex2f(cx + s - arm, cy - s);
    glVertex2f(cx + s, cy - s); glVertex2f(cx + s, cy - s + arm);
    /* bottom-left */
    glVertex2f(cx - s, cy + s); glVertex2f(cx - s + arm, cy + s);
    glVertex2f(cx - s, cy + s); glVertex2f(cx - s, cy + s - arm);
    /* bottom-right */
    glVertex2f(cx + s, cy + s); glVertex2f(cx + s - arm, cy + s);
    glVertex2f(cx + s, cy + s); glVertex2f(cx + s, cy + s - arm);
    glEnd();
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
    r->window = SDL_CreateWindow("Augma Player", SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED, 960, 540, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE |
        SDL_WINDOW_ALLOW_HIGHDPI);
    if (!r->window) goto fail;
    SDL_SetWindowMinimumSize(r->window, 480, 270);
    SDL_SetWindowHitTest(r->window, hit_test, r);
    r->gl = SDL_GL_CreateContext(r->window);
    if (!r->gl) goto fail;

    r->gl_use_program = (pfn_glUseProgram)SDL_GL_GetProcAddress("glUseProgram");
    r->gl_bind_vao = (pfn_glBindVertexArray)SDL_GL_GetProcAddress("glBindVertexArray");
    r->gl_bind_buffer = (pfn_glBindBuffer)SDL_GL_GetProcAddress("glBindBuffer");
    r->show_until = SDL_GetTicks() + 1500;
    r->last_tick = SDL_GetTicks();
    r->hud_alpha = 1.0f;

    mpv_opengl_init_params gl = { .get_proc_address = get_proc };
    mpv_render_param params[] = {
        { MPV_RENDER_PARAM_API_TYPE, MPV_RENDER_API_TYPE_OPENGL },
        { MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl }, { 0 }
    };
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
    int ww = 960, wh = 540;
    SDL_GetWindowSize(r->window, &ww, &wh);
    struct hud_layout l = compute_layout(ww, wh);

    if (SDL_WaitEventTimeout(&event, timeout_ms)) {
        do {
            SDL_GetWindowSize(r->window, &ww, &wh);
            l = compute_layout(ww, wh);

            if (event.type == SDL_QUIT) return -2;
            if (event.type == SDL_MOUSEMOTION) {
                r->mouse_x = event.motion.x;
                r->mouse_y = event.motion.y;
                r->show_until = SDL_GetTicks() + 1500;
                redraw = 1;
                if (r->dragging == 1) seek_at(r, event.motion.x, &l);
                if (r->dragging == 2) set_volume_at(r, event.motion.x, &l);
                int dw, dh;
                SDL_GL_GetDrawableSize(r->window, &dw, &dh);
                char xbuf[24], ybuf[24];
                snprintf(xbuf, sizeof(xbuf), "%d", ww ? event.motion.x * dw / ww : 0);
                snprintf(ybuf, sizeof(ybuf), "%d", wh ? event.motion.y * dh / wh : 0);
                const char *cmd[] = {"mouse", xbuf, ybuf, NULL};
                mpv_command_async(r->player, 0, cmd);
            } else if (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) {
                r->mouse_x = event.button.x;
                r->mouse_y = event.button.y;
                if (event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT && r->dragging) {
                    r->dragging = 0;
                    redraw = 1;
                    continue;
                }
                if (event.button.button == SDL_BUTTON_LEFT && r->hud_alpha > 0.1f &&
                    pt_in(event.button.x, event.button.y, l.bar_x, l.bar_y, l.bar_w, l.bar_h)) {
                    if (event.type == SDL_MOUSEBUTTONDOWN) {
                        int x = event.button.x, y = event.button.y;
                        if (pt_in(x, y, l.seek_x - 6, l.seek_y - 10, l.seek_w + 12, 20)) {
                            r->dragging = 1;
                            seek_at(r, x, &l);
                        } else if (pt_in(x, y, l.play_x, l.play_y, l.play_w, l.play_h)) {
                            const char *cmd[] = {"cycle", "pause", NULL};
                            mpv_command_async(r->player, 0, cmd);
                        } else if (pt_in(x, y, l.back_x, l.back_y, l.back_w, l.back_h)) {
                            skip_by(r, -10.0);
                        } else if (pt_in(x, y, l.fwd_x, l.fwd_y, l.fwd_w, l.fwd_h)) {
                            skip_by(r, 10.0);
                        } else if (pt_in(x, y, l.mute_x, l.mute_y, l.mute_w, l.mute_h)) {
                            toggle_mute(r);
                        } else if (pt_in(x, y, l.vol_x - 4, l.vol_y - 10, l.vol_w + 8, 20)) {
                            r->dragging = 2;
                            set_volume_at(r, x, &l);
                        } else if (pt_in(x, y, l.audio_x, l.audio_y, l.audio_w, l.audio_h)) {
                            cycle_audio(r);
                        } else if (pt_in(x, y, l.fs_x, l.fs_y, l.fs_w, l.fs_h)) {
                            toggle_fullscreen(r);
                        }
                    }
                    r->show_until = SDL_GetTicks() + 1500;
                    redraw = 1;
                    continue;
                }
                if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT &&
                    event.button.clicks == 2) {
                    toggle_fullscreen(r);
                    r->show_until = SDL_GetTicks() + 1500;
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
                if (event.wheel.y) adjust_volume(r, event.wheel.y > 0 ? 5.0 : -5.0);
                redraw = 1;
            } else if (event.type == SDL_KEYDOWN && !event.key.repeat) {
                r->show_until = SDL_GetTicks() + 1500;
                redraw = 1;
                SDL_Keycode sym = event.key.keysym.sym;
                if (sym == SDLK_SPACE) {
                    const char *cmd[] = {"cycle", "pause", NULL};
                    mpv_command_async(r->player, 0, cmd);
                } else if (sym == SDLK_LEFT) {
                    skip_by(r, -10.0);
                } else if (sym == SDLK_RIGHT) {
                    skip_by(r, 10.0);
                } else if (sym == SDLK_UP) {
                    adjust_volume(r, 5.0);
                } else if (sym == SDLK_DOWN) {
                    adjust_volume(r, -5.0);
                } else if (sym == SDLK_m) {
                    toggle_mute(r);
                } else if (sym == SDLK_a) {
                    cycle_audio(r);
                } else if (sym == SDLK_f) {
                    toggle_fullscreen(r);
                } else if (sym == SDLK_ESCAPE) {
                    if (SDL_GetWindowFlags(r->window) & SDL_WINDOW_FULLSCREEN_DESKTOP)
                        SDL_SetWindowFullscreen(r->window, 0);
                } else {
                    const char *key = SDL_GetKeyName(sym);
                    const char *cmd[] = {"keypress", key, NULL};
                    mpv_command_async(r->player, 0, cmd);
                }
            } else if (event.type == SDL_WINDOWEVENT &&
                       event.window.event == SDL_WINDOWEVENT_LEAVE) {
                r->mouse_x = -1;
                r->mouse_y = -1;
                r->show_until = SDL_GetTicks() + 250;
                redraw = 1;
            } else if (event.type == SDL_WINDOWEVENT &&
                       event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED &&
                       r->video_width && r->video_height &&
                       !(SDL_GetWindowFlags(r->window) & SDL_WINDOW_FULLSCREEN_DESKTOP)) {
                int h = (int)((long long)event.window.data1 * r->video_height / r->video_width);
                if (h != event.window.data2) SDL_SetWindowSize(r->window, event.window.data1, h);
                redraw = 1;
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

    Uint32 now = SDL_GetTicks();
    float dt = (float)(now - r->last_tick) / 1000.0f;
    if (dt > 0.1f) dt = 0.1f;
    r->last_tick = now;

    SDL_GetWindowSize(r->window, &ww, &wh);
    l = compute_layout(ww, wh);
    int hovered_bar = pt_in(r->mouse_x, r->mouse_y, l.bar_x, l.bar_y, l.bar_w, l.bar_h);
    int want_hud = (now < r->show_until || r->dragging || hovered_bar);
    float prev_hud = r->hud_alpha;
    if (want_hud) r->hud_alpha += dt / 0.12f;
    else r->hud_alpha -= dt / 0.16f;
    if (r->hud_alpha < 0.0f) r->hud_alpha = 0.0f;
    if (r->hud_alpha > 1.0f) r->hud_alpha = 1.0f;
    if (r->hud_alpha != prev_hud) redraw = 1;

    float prev_osd = r->osd_alpha;
    if (now < r->osd_until && r->osd_text[0]) r->osd_alpha += dt / 0.12f;
    else r->osd_alpha -= dt / 0.25f;
    if (r->osd_alpha < 0.0f) r->osd_alpha = 0.0f;
    if (r->osd_alpha > 1.0f) r->osd_alpha = 1.0f;
    if (r->osd_alpha != prev_osd) redraw = 1;

    int updated = (mpv_render_context_update(r->mpv) & MPV_RENDER_UPDATE_FRAME) != 0;
    if (!updated && !redraw) return 0;

    mpv_render_frame_info info = {0};
    if (updated) {
        mpv_render_param query = { MPV_RENDER_PARAM_NEXT_FRAME_INFO, &info };
        if (mpv_render_context_get_info(r->mpv, query) < 0) return -1;
    }

    int dw, dh, flip = 1;
    SDL_GL_GetDrawableSize(r->window, &dw, &dh);
    mpv_opengl_fbo fbo = { .fbo = 0, .w = dw, .h = dh };
    mpv_render_param params[] = {
        { MPV_RENDER_PARAM_OPENGL_FBO, &fbo },
        { MPV_RENDER_PARAM_FLIP_Y, &flip }, { 0 }
    };
    mpv_render_context_render(r->mpv, params);

    if ((r->hud_alpha > 0.01f || r->osd_alpha > 0.01f) && ww > 320 && wh > 120) {
        if (r->gl_use_program) r->gl_use_program(0);
        if (r->gl_bind_vao) r->gl_bind_vao(0);
        if (r->gl_bind_buffer) {
            r->gl_bind_buffer(GL_ARRAY_BUFFER, 0);
            r->gl_bind_buffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        }

        glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_VIEWPORT_BIT | GL_SCISSOR_BIT | GL_CURRENT_BIT | GL_LINE_BIT);
        glViewport(0, 0, dw, dh);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_TEXTURE_2D);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadIdentity();
        glOrtho(0.0, (double)ww, (double)wh, 0.0, -1.0, 1.0);
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadIdentity();

        /* Floating HUD Bar */
        if (r->hud_alpha > 0.01f) {
            float a = r->hud_alpha;
            draw_rounded_rect((float)l.bar_x, (float)l.bar_y, (float)l.bar_w, (float)l.bar_h,
                              12.0f, 0.08f, 0.09f, 0.11f, 0.84f * a);
            draw_rounded_border((float)l.bar_x + 0.5f, (float)l.bar_y + 0.5f,
                                (float)l.bar_w - 1.0f, (float)l.bar_h - 1.0f,
                                12.0f, 1.0f, 1.0f, 1.0f, 0.14f * a);

            double pos = 0, duration = 0;
            int seekable = 0;
            if (r->timeline.seek) {
                pos = r->timeline.position(r->timeline.ctx);
                duration = r->timeline.duration(r->timeline.ctx);
                seekable = duration > 0;
            } else {
                mpv_get_property(r->player, "seekable", MPV_FORMAT_FLAG, &seekable);
                mpv_get_property(r->player, "time-pos", MPV_FORMAT_DOUBLE, &pos);
                mpv_get_property(r->player, "duration", MPV_FORMAT_DOUBLE, &duration);
            }
            int can_seek = seekable && duration > 0;
            int force_h = (duration >= 3600.0 || pos >= 3600.0);

            /* Elapsed & Duration labels */
            char t_pos[24], t_dur[24];
            format_time_str(t_pos, sizeof(t_pos), pos, force_h);
            float pos_w = measure_text(t_pos, 1.5f);
            draw_text((float)(l.seek_x - 10) - pos_w, (float)l.seek_y - 5.0f, t_pos, 1.5f, 0.92f, 0.93f, 0.95f, a);

            if (can_seek) {
                format_time_str(t_dur, sizeof(t_dur), duration, force_h);
                draw_text((float)(l.seek_x + l.seek_w + 10), (float)l.seek_y - 5.0f, t_dur, 1.5f, 0.72f, 0.75f, 0.80f, a);
            } else {
                draw_text((float)(l.seek_x + l.seek_w + 14), (float)l.seek_y - 5.0f, "LIVE", 1.5f, 1.0f, 0.42f, 0.42f, a);
            }

            /* Seek bar */
            int seek_hover = pt_in(r->mouse_x, r->mouse_y, l.seek_x - 6, l.seek_y - 10, l.seek_w + 12, 20) || r->dragging == 1;
            float th = (seek_hover && can_seek) ? 6.0f : 4.0f;
            draw_rounded_rect((float)l.seek_x, (float)l.seek_y - th * 0.5f, (float)l.seek_w, th,
                              th * 0.5f, 1.0f, 1.0f, 1.0f, 0.22f * a);
            if (can_seek) {
                double frac = pos / duration;
                if (frac < 0.0) frac = 0.0;
                if (frac > 1.0) frac = 1.0;
                float fill_w = (float)(l.seek_w * frac);
                if (fill_w > 1.0f) {
                    draw_rounded_rect((float)l.seek_x, (float)l.seek_y - th * 0.5f, fill_w, th,
                                      th * 0.5f, 0.23f, 0.51f, 0.96f, a);
                }
                if (seek_hover) {
                    draw_circle((float)l.seek_x + fill_w, (float)l.seek_y, 6.0f, 1.0f, 1.0f, 1.0f, a);
                }
            }

            /* Buttons */
            int paused = 0, muted = 0;
            double volume = 100.0;
            mpv_get_property(r->player, "pause", MPV_FORMAT_FLAG, &paused);
            mpv_get_property(r->player, "mute", MPV_FORMAT_FLAG, &muted);
            mpv_get_property(r->player, "volume", MPV_FORMAT_DOUBLE, &volume);
            if (volume < 0) volume = 0;
            if (volume > 100) volume = 100;

            draw_hover_bg(pt_in(r->mouse_x, r->mouse_y, l.mute_x, l.mute_y, l.mute_w, l.mute_h),
                          l.mute_x, l.mute_y, l.mute_w, l.mute_h, a);
            draw_speaker_icon((float)l.mute_x + l.mute_w * 0.5f, (float)l.mute_y + l.mute_h * 0.5f, muted || volume <= 0.5, a);

            /* Volume track */
            int vol_hover = pt_in(r->mouse_x, r->mouse_y, l.vol_x - 4, l.vol_y - 10, l.vol_w + 8, 20) || r->dragging == 2;
            float vfill = muted ? 0.0f : (float)(l.vol_w * volume / 100.0);
            draw_rounded_rect((float)l.vol_x, (float)l.vol_y - 2.0f, (float)l.vol_w, 4.0f, 2.0f, 1.0f, 1.0f, 1.0f, 0.22f * a);
            if (vfill > 1.0f) {
                draw_rounded_rect((float)l.vol_x, (float)l.vol_y - 2.0f, vfill, 4.0f, 2.0f, 0.92f, 0.94f, 0.98f, a);
            }
            draw_circle((float)l.vol_x + vfill, (float)l.vol_y, vol_hover ? 5.5f : 4.2f, 1.0f, 1.0f, 1.0f, a);

            /* Center transport */
            float skip_a = can_seek ? a : 0.30f * a;
            if (can_seek) {
                draw_hover_bg(pt_in(r->mouse_x, r->mouse_y, l.back_x, l.back_y, l.back_w, l.back_h),
                              l.back_x, l.back_y, l.back_w, l.back_h, a);
                draw_hover_bg(pt_in(r->mouse_x, r->mouse_y, l.fwd_x, l.fwd_y, l.fwd_w, l.fwd_h),
                              l.fwd_x, l.fwd_y, l.fwd_w, l.fwd_h, a);
            }
            draw_skip_icon((float)l.back_x + l.back_w * 0.5f, (float)l.back_y + l.back_h * 0.5f, -1, skip_a);
            draw_skip_icon((float)l.fwd_x + l.fwd_w * 0.5f, (float)l.fwd_y + l.fwd_h * 0.5f, 1, skip_a);

            draw_hover_bg(pt_in(r->mouse_x, r->mouse_y, l.play_x, l.play_y, l.play_w, l.play_h),
                          l.play_x, l.play_y, l.play_w, l.play_h, a);
            draw_play_icon((float)l.play_x + l.play_w * 0.5f, (float)l.play_y + l.play_h * 0.5f, paused, a);

            /* Right utility buttons */
            draw_hover_bg(pt_in(r->mouse_x, r->mouse_y, l.audio_x, l.audio_y, l.audio_w, l.audio_h),
                          l.audio_x, l.audio_y, l.audio_w, l.audio_h, a);
            draw_audio_icon((float)l.audio_x + l.audio_w * 0.5f, (float)l.audio_y + l.audio_h * 0.5f, a);

            int is_fs = (SDL_GetWindowFlags(r->window) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
            draw_hover_bg(pt_in(r->mouse_x, r->mouse_y, l.fs_x, l.fs_y, l.fs_w, l.fs_h),
                          l.fs_x, l.fs_y, l.fs_w, l.fs_h, a);
            draw_fullscreen_icon((float)l.fs_x + l.fs_w * 0.5f, (float)l.fs_y + l.fs_h * 0.5f, is_fs, a);
        }

        /* Floating OSD Toast */
        if (r->osd_alpha > 0.01f && r->osd_text[0]) {
            float oa = r->osd_alpha;
            float tw = measure_text(r->osd_text, 1.8f);
            float pw = tw + 28.0f;
            float ph = 30.0f;
            float px = ((float)ww - pw) * 0.5f;
            float py = 26.0f;
            draw_rounded_rect(px, py, pw, ph, 15.0f, 0.08f, 0.09f, 0.11f, 0.84f * oa);
            draw_rounded_border(px + 0.5f, py + 0.5f, pw - 1.0f, ph - 1.0f, 15.0f, 1.0f, 1.0f, 1.0f, 0.15f * oa);
            draw_text(px + 14.0f, py + 9.0f, r->osd_text, 1.8f, 1.0f, 1.0f, 1.0f, oa);
        }

        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
        glPopAttrib();
    }

    SDL_GL_SwapWindow(r->window);
    if (updated) mpv_render_context_report_swap(r->mpv);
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
