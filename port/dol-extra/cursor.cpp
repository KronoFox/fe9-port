/* cursor.cpp: the mouse pointer is the gauntlet of the game's menus (settings.ini input.cursor =
   glove | arrow). The picture is the disc's own (window/route.tpl image 19, 40x40, or the texture
   pack's), mirrored and turned so that the finger points like a pointer, and made for the size of
   the window. It is a system cursor: it moves with the mouse even when a frame takes long.
   It hides while a controller or the keyboard is used, until the mouse moves. */
#include "fe9/cursor.h"
#include "fe9/gamemenu.h"
#include "fe9/mods.h"

#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

int fe9_modbuild_open(void);

namespace {
constexpr float kTurn = 22.f * 0.017453292f;   /* clockwise, after mirroring */
constexpr float kSize = 23.f;                  /* the glove's 40 units at this many of the picture's 448 lines */

std::mutex gM;
std::shared_ptr<const Fe9Img> gArt;
bool gHd;
unsigned gArtSerial;
uint64_t gMoved;   /* main thread */

/* premultiplied RGBA, float */
struct Pic {
    int w = 0, h = 0;
    std::vector<float> px;
    Pic(int w_, int h_) : w(w_), h(h_), px((size_t)w_ * h_ * 4) {}
    float* at(int x, int y) { return &px[((size_t)y * w + x) * 4]; }
};

/* one channel, k times larger, smoothed with a Gaussian of `sigma` source pixels */
std::vector<float> smooth(const std::vector<float>& in, int w, int h, int k, float sigma) {
    const int r = (int)std::ceil(sigma * k * 3);
    std::vector<float> g(2 * r + 1);
    float sum = 0;
    for (int i = -r; i <= r; i++) sum += g[i + r] = std::exp(-0.5f * i * i / (sigma * k * sigma * k));
    std::vector<float> a((size_t)w * k * h), out((size_t)w * k * h * k);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w * k; x++) {
            float s = 0;
            for (int i = -r; i <= r; i++)
                if (int q = x + i; q >= 0 && q < w * k) s += g[i + r] * in[(size_t)y * w + q / k];
            a[(size_t)y * w * k + x] = s / sum;
        }
    for (int y = 0; y < h * k; y++)
        for (int i = -r; i <= r; i++)
            if (int q = y + i; q >= 0 && q < h * k) {
                const float* s = &a[(size_t)(q / k) * w * k];
                float *d = &out[(size_t)y * w * k], f = g[i + r] / sum;
                for (int x = 0; x < w * k; x++) d[x] += f * s[x];
            }
    return out;
}
float step(float x, float at, float width) { return std::clamp((x - at) / width + 0.5f, 0.f, 1.f); }

/* the 40x40 pixel drawing eight times as large with even outlines: the colours smoothed without
   the black lines, the lines drawn new along the smoothed shape */
Pic redraw(const Fe9Img& im) {
    const int pad = 4, w = im.w + 2 * pad, h = im.h + 2 * pad, k = 8;
    std::vector<float> alpha((size_t)w * h), fill((size_t)w * h), c[3];
    for (auto& v : c) v.resize((size_t)w * h);
    for (int y = 0; y < im.h; y++)
        for (int x = 0; x < im.w; x++) {
            const uint8_t* p = &im.px[((size_t)y * im.w + x) * 4];
            const size_t i = (size_t)(y + pad) * w + x + pad;
            alpha[i] = p[3] > 127;
            fill[i] = alpha[i] && p[0] + p[1] + p[2] >= 90;
            for (int n = 0; n < 3; n++) c[n][i] = p[n] * fill[i];
        }
    const std::vector<float> shape = smooth(alpha, w, h, k, 0.9f), den = smooth(fill, w, h, k, 0.42f);
    Pic out(w * k, h * k);
    for (int n = 0; n < 3; n++) c[n] = smooth(c[n], w, h, k, 0.42f);
    static const float kLine[3] = {12, 12, 16};
    for (size_t i = 0; i < shape.size(); i++) {
        const float a = step(shape[i], 0.5f, 0.1f), in = step(shape[i], 0.86f, 0.1f);
        for (int n = 0; n < 3; n++) {
            const float v = std::clamp((c[n][i] / std::max(den[i], 1e-3f) - 120) * 1.12f + 128, 0.f, 255.f);
            out.px[i * 4 + n] = (v * in + kLine[n] * (1 - in)) * a;
        }
        out.px[i * 4 + 3] = a;
    }
    return out;
}
Pic plain(const Fe9Img& im) {
    const int pad = im.w / 10;
    Pic out(im.w + 2 * pad, im.h + 2 * pad);
    for (int y = 0; y < im.h; y++)
        for (int x = 0; x < im.w; x++) {
            const uint8_t* p = &im.px[((size_t)y * im.w + x) * 4];
            float* d = out.at(x + pad, y + pad);
            d[3] = p[3] / 255.f;
            for (int n = 0; n < 3; n++) d[n] = p[n] * d[3];
        }
    return out;
}

/* mirrored, turned, `units` source units (of 40 + the margin) to `size` pixels, cut to its content */
SDL_Surface* make(const Pic& src, int size, int& hotX, int& hotY) {
    const float scale = (float)src.w / size, co = std::cos(kTurn), si = std::sin(kTurn);
    std::vector<uint8_t> px((size_t)size * size * 4);
    constexpr int kSub = 5;
    int x0 = size, y0 = size, x1 = -1, y1 = -1;
    float best = 1e9f;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            float s[4] = {};
            for (int j = 0; j < kSub; j++)
                for (int i = 0; i < kSub; i++) {
                    const float dx = x + (i + 0.5f) / kSub - size * 0.5f, dy = y + (j + 0.5f) / kSub - size * 0.5f;
                    const float ux = (co * dx + si * dy) * scale, uy = (-si * dx + co * dy) * scale;
                    const float fx = src.w * 0.5f - ux - 0.5f, fy = src.h * 0.5f + uy - 0.5f;
                    const int ix = (int)std::floor(fx), iy = (int)std::floor(fy);
                    if (ix < 0 || iy < 0 || ix + 1 >= src.w || iy + 1 >= src.h) continue;
                    const float tx = fx - ix, ty = fy - iy;
                    const float *a = const_cast<Pic&>(src).at(ix, iy), *b = a + src.w * 4;
                    for (int n = 0; n < 4; n++) s[n] += (a[n] * (1 - tx) + a[n + 4] * tx) * (1 - ty) + (b[n] * (1 - tx) + b[n + 4] * tx) * ty;
                }
            const float a = s[3] / (kSub * kSub);
            uint8_t* d = &px[((size_t)y * size + x) * 4];
            d[3] = (uint8_t)std::lround(std::clamp(a, 0.f, 1.f) * 255);
            for (int n = 0; n < 3; n++) d[n] = s[3] > 0 ? (uint8_t)std::clamp(s[n] / s[3], 0.f, 255.f) : 0;
            if (d[3] < 8) continue;
            x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
            if (d[3] > 128)   /* the fingertip: furthest to the upper left */
                if (const float f = x + y * 0.75f; f < best) best = f, hotX = x, hotY = y;
        }
    if (x1 < 0) return nullptr;
    SDL_Surface* o = SDL_CreateSurface(x1 - x0 + 1, y1 - y0 + 1, SDL_PIXELFORMAT_RGBA32);
    if (!o) return nullptr;
    for (int y = y0; y <= y1; y++) memcpy((uint8_t*)o->pixels + (y - y0) * o->pitch, &px[((size_t)y * size + x0) * 4], (size_t)o->w * 4);
    hotX -= x0, hotY -= y0;
    return o;
}
}  // namespace

void fe9_cursor_art(std::shared_ptr<const Fe9Img> img, bool hd) {
    std::lock_guard lk{gM};
    if (img == gArt) return;
    gArt = std::move(img), gHd = hd, gArtSerial++;
}

void fe9_cursor_moved(void) { gMoved = SDL_GetTicks(); }

void fe9_cursor_tick(SDL_Window* w, bool byKey, bool pointer, bool movie) {
    static SDL_Cursor* glove;
    static int madeSize;
    static unsigned madeSerial;
    const bool windows = (fe9_mods_settings_open() && fe9_gamemenu_classic()) || fe9_modbuild_open();   /* Dear ImGui's: its own pointers */
    if (ImGui::GetCurrentContext()) {
        ImGuiConfigFlags& f = ImGui::GetIO().ConfigFlags;
        f = windows ? f & ~ImGuiConfigFlags_NoMouseCursorChange : f | ImGuiConfigFlags_NoMouseCursorChange;
    }
    int ww = 0, wh = 0;
    if (windows || !SDL_GetWindowSizeInPixels(w, &ww, &wh) || wh <= 0) return;
    /* the size of the picture's lines: 4:3 or 16:9 inside the window */
    const float lines = std::min((float)wh, ww * (fe9_wide() ? 9.f / 16.f : 3.f / 4.f));
    const int size = std::clamp((int)std::lround(lines / 448.f * kSize * 1.2f), 28, 160);   /* with its margin */
    std::shared_ptr<const Fe9Img> art;
    bool hd;
    unsigned serial;
    {
        std::lock_guard lk{gM};
        art = gArt, hd = gHd, serial = gArtSerial;
    }
    if (art && (serial != madeSerial || size != madeSize)) {
        static Pic big(0, 0);
        if (serial != madeSerial) big = hd ? plain(*art) : redraw(*art);
        madeSerial = serial, madeSize = size;
        int hx = 0, hy = 0;
        if (SDL_Surface* s = make(big, size, hx, hy)) {
            if (const char* to = getenv("FE9_CURSOR_DUMP")) SDL_SavePNG(s, to);
            SDL_Cursor* c = SDL_CreateColorCursor(s, hx, hy);
            fprintf(stderr, "fe9-cursor: glove %dx%d, tip %d,%d (%s)%s\n", s->w, s->h, hx, hy, hd ? "HD" : "disc", c ? "" : SDL_GetError());
            SDL_DestroySurface(s);
            if (c) {
                SDL_SetCursor(c);
                if (glove) SDL_DestroyCursor(glove);
                glove = c;
            }
        }
    }
    SDL_Cursor* want = glove && strcmp(fe9_setting_str("input.cursor", "glove"), "arrow") != 0 ? glove : SDL_GetDefaultCursor();
    if (want && SDL_GetCursor() != want) SDL_SetCursor(want);
    const uint64_t idle = SDL_GetTicks() - gMoved;
    const bool show = idle < 500 || (byKey && (movie ? idle < 1500 : pointer || idle < 3000));
    if (show != SDL_CursorVisible()) show ? SDL_ShowCursor() : SDL_HideCursor();
}
