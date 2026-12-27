/* gamemenu.cpp: the mod menu drawn like one of the game's own menus (docs/port/MOD_MENU.md).
   Model: the FE10 port's port/rvl-extra/gamemenu.cpp, with Path of Radiance's art.

   Art (all read from the disc through the DVD layer, every image looked up as a texture-pack key
   first, so the HD pack's 4x images are used when the texture switches say HD):
     window/xinfo.tpl  43  top ornament of the map menu (120x24 CMPR, silver; ends hold the side
                           line, x 24..35 / 84..95 only the straight double line: stretched)
                       44  bottom ornament (x 28..31 / 84..91 stretched)
                       45  side line (8x8 CMPR, the left 4 columns; mirrored on the right)
                       46  fill (112x8 CMPR, dark red, lighter at both ends; stretched, translucent)
                       67  highlight bar end (40x24 I4, fades in left to right; mirrored)
                       68  highlight bar middle (8x24 I4)
     window/route.tpl  19  the gauntlet pointer (40x40 CMPR)
     window/icon.tpl    0  button glyphs (768x216 CI8, 24 px cells; row 1: A 7, B 8, control
                           stick with up/down arrows 21, with left/right arrows 22). The key
                           includes the palette hash, so the button-icons mod's glyphs show.
     Fonts/system.cms      the menu font (map menu, unit menu), read through the disc layer: with
                           the sharp-font mod on that is the mod's file (and its enlarged sheets)
   The pieces were identified with FE9_TEX_DUMP (the textures Aurora binds when the map menu opens)
   and tools/mods/texkeys.py; see MOD_MENU.md.

   Sounds: the game's SFX_SYS_* effects through fn_801475FC (names copied into game memory).

   Drawing: every frame the menu records its draw commands in picture units (the 4:3 picture is
   448 units high). With a window they go to Dear ImGui's foreground draw list (Aurora uploads the
   RGBA textures); the commands of the frame are also kept for screenshots (FE9_PAD_CTL "shot",
   FE9_SHOT): the EFB read-back has no ImGui layer, so gx_aurora.cpp paints them onto the picture
   on the CPU (fe9_overlay_composite). Offscreen runs (no ImGui at all) work the same way, so the
   menu can be tested and screenshotted headless.

   Input: the GameCube controller as PADRead builds it (fe9_gamemenu_pad, pad_dol.cpp):
   keyboard, controllers and FE9_PAD_CTL / FE9_PAD_SCRIPT presses alike. D-pad or control stick
   select (with repeat) and change values, A confirms, B goes back / closes. The game gets no
   input while the menu is open, and none after it closes until every button is released.
   Mouse (window): hovering selects, a click activates (on the value: left/right half steps it),
   the wheel moves the selection, right click = back. */
#include "fe9/cursor.h"
#include "fe9/encounter.h"
#include "fe9/extras.h"
#include "fe9/gamemenu.h"
#include "fe9/keyicons.h"
#include "fe9/update.h"
#include "fe9/mouse.h"
#include "fe9/ui.h"
#include "fe9/mods.h"

#include <aurora/aurora.h>
#include <aurora/imgui.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

bool fe9_dvd_read_disc(const std::string& path, std::vector<uint8_t>& out);   /* dvd_dol.cpp */
extern "C" {
void* fe9_alloc(size_t size, size_t align);          /* os_min.cpp: memory inside the game window */
void fn_801475FC(const char* name, int volume);       /* game: sound effect by name */
}

namespace {

/* ------------------------------------------------------------------ files and textures */

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* LZ10 (.cms / .cmp); data without the 0x10 header is returned as is */
std::vector<uint8_t> lz10(const std::vector<uint8_t>& in) {
    if (in.size() < 4 || in[0] != 0x10) return in;
    size_t size = in[1] | in[2] << 8 | in[3] << 16, p = 4;
    if (size == 0 && in.size() >= 8) size = in[4] | in[5] << 8 | in[6] << 16 | (size_t)in[7] << 24, p = 8;
    std::vector<uint8_t> out(size);
    size_t o = 0;
    while (o < size && p < in.size()) {
        uint8_t flags = in[p++];
        for (int b = 0; b < 8 && o < size; b++, flags <<= 1) {
            if (flags & 0x80) {
                if (p + 1 >= in.size()) return {};
                uint8_t b1 = in[p++], b2 = in[p++];
                size_t len = (b1 >> 4) + 3, disp = ((size_t)(b1 & 15) << 8 | b2) + 1;
                if (disp > o) return {};
                for (size_t k = 0; k < len && o < size; k++, o++) out[o] = out[o - disp];
            } else {
                if (p >= in.size()) return {};
                out[o++] = in[p++];
            }
        }
    }
    return out;
}

/* XXH64 (seed 0), the hash of the texture-pack keys */
uint64_t xxh64(const uint8_t* p, size_t len) {
    const uint64_t P1 = 11400714785074694791ULL, P2 = 14029467366897019727ULL, P3 = 1609587929392839161ULL,
                   P4 = 9650029242287828579ULL, P5 = 2870177450012600261ULL;
    auto rotl = [](uint64_t x, int r) { return (x << r) | (x >> (64 - r)); };
    auto rd64 = [](const uint8_t* q) { uint64_t v; memcpy(&v, q, 8); return v; };   /* little endian host */
    auto rd32 = [](const uint8_t* q) { uint32_t v; memcpy(&v, q, 4); return (uint64_t)v; };
    auto round = [&](uint64_t acc, uint64_t in) { acc += in * P2; acc = rotl(acc, 31); return acc * P1; };
    auto merge = [&](uint64_t acc, uint64_t v) { acc ^= round(0, v); return acc * P1 + P4; };
    const uint8_t* end = p + len;
    uint64_t h;
    if (len >= 32) {
        uint64_t v1 = P1 + P2, v2 = P2, v3 = 0, v4 = 0 - P1;
        for (; p + 32 <= end; p += 32) {
            v1 = round(v1, rd64(p));
            v2 = round(v2, rd64(p + 8));
            v3 = round(v3, rd64(p + 16));
            v4 = round(v4, rd64(p + 24));
        }
        h = rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18);
        h = merge(merge(merge(merge(h, v1), v2), v3), v4);
    } else {
        h = P5;
    }
    h += len;
    for (; p + 8 <= end; p += 8) h = rotl(h ^ round(0, rd64(p)), 27) * P1 + P4;
    if (p + 4 <= end) h = rotl(h ^ (rd32(p) * P1), 23) * P2 + P3, p += 4;
    for (; p < end; p++) h = rotl(h ^ (*p * P5), 11) * P1;
    h ^= h >> 33;
    h *= P2;
    h ^= h >> 29;
    h *= P3;
    h ^= h >> 32;
    return h;
}

using Img = Fe9Img;   /* RGBA pixels of a texture (the disc image or the HD replacement) */
struct Tex {
    int w = 0, h = 0;        /* size of the ORIGINAL texture (uv maths); the image may be 4x */
    bool hd = false;
    std::shared_ptr<Img> img;
    ImTextureID id = 0;      /* uploaded to Dear ImGui on first use with a window */
    bool idBig = false;      /* id is the picture at twice the size */
    unsigned idFrame = 0;    /* emitImGui call that created id: drawn from the next one on */
    explicit operator bool() const { return img != nullptr; }
};

std::shared_ptr<Img> fromSurface(SDL_Surface* s) {   /* takes s */
    if (!s) return nullptr;
    SDL_Surface* c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(s);
    if (!c) return nullptr;
    auto img = std::make_shared<Img>();
    img->w = c->w, img->h = c->h;
    img->px.resize((size_t)c->w * c->h * 4);
    for (int y = 0; y < c->h; y++) memcpy(&img->px[(size_t)y * c->w * 4], (uint8_t*)c->pixels + y * c->pitch, (size_t)c->w * 4);
    SDL_DestroySurface(c);
    return img;
}
std::shared_ptr<Img> loadPng(const std::string& path) { return fromSurface(SDL_LoadPNG(path.c_str())); }
/* the size of a picture that fits scale screen pixels per picture unit (the smaller one is a 4x sheet).
   The menu's pictures have no mipmaps: the 8x sheet in a small window would skip pixels */
std::shared_ptr<Img> levelFor(const std::shared_ptr<Img>& im, float scale) {
    if (!im || !im->big || scale <= 4.f) return im;
    std::call_once(im->big->once, [&] { im->big->img = loadPng(im->big->path); });
    return im->big->img ? im->big->img : im;
}

/* one GX texture -> RGBA. white: intensity formats become white with the intensity as alpha */
void rgb5a3(uint16_t v, uint8_t* o) {
    if (v & 0x8000) {
        o[0] = (uint8_t)((v >> 10 & 31) * 255 / 31), o[1] = (uint8_t)((v >> 5 & 31) * 255 / 31), o[2] = (uint8_t)((v & 31) * 255 / 31), o[3] = 255;
    } else {
        o[0] = (uint8_t)((v >> 8 & 15) * 17), o[1] = (uint8_t)((v >> 4 & 15) * 17), o[2] = (uint8_t)((v & 15) * 17), o[3] = (uint8_t)((v >> 12 & 7) * 255 / 7);
    }
}
void palColor(uint16_t v, int pfmt, uint8_t* o) {
    if (pfmt == 0) o[0] = o[1] = o[2] = (uint8_t)(v & 0xFF), o[3] = (uint8_t)(v >> 8);   /* IA8 */
    else if (pfmt == 1) o[0] = (uint8_t)((v >> 11) * 255 / 31), o[1] = (uint8_t)((v >> 5 & 63) * 255 / 63), o[2] = (uint8_t)((v & 31) * 255 / 31), o[3] = 255;
    else rgb5a3(v, o);
}
size_t texBytes(int fmt, int w, int h) {
    int bw = 8, bh = 8, bpp = 4;
    switch (fmt) {
    case 0: case 8: case 14: bw = 8, bh = 8, bpp = 4; break;
    case 1: case 2: case 9: bw = 8, bh = 4, bpp = 8; break;
    case 3: case 4: case 5: case 10: bw = 4, bh = 4, bpp = 16; break;
    case 6: bw = 4, bh = 4, bpp = 32; break;
    default: return 0;
    }
    size_t bx = (size_t)(w + bw - 1) / bw, by = (size_t)(h + bh - 1) / bh;
    return bx * by * bw * bh * bpp / 8;
}
std::vector<uint8_t> decodeGX(const uint8_t* d, int w, int h, int fmt, bool white, const uint8_t* pal = nullptr,
                              int pfmt = 2) {
    std::vector<uint8_t> out((size_t)w * h * 4, 0);
    auto put = [&](int x, int y, const uint8_t* c) {
        if (x < w && y < h) memcpy(&out[((size_t)y * w + x) * 4], c, 4);
    };
    auto inten = [&](int x, int y, uint8_t i, uint8_t a) {
        uint8_t c[4] = {white ? (uint8_t)255 : i, white ? (uint8_t)255 : i, white ? (uint8_t)255 : i, a};
        put(x, y, c);
    };
    const uint8_t* p = d;
    switch (fmt) {
    case 0:   /* I4 */
        for (int ty = 0; ty < h; ty += 8)
            for (int tx = 0; tx < w; tx += 8)
                for (int y = 0; y < 8; y++)
                    for (int x = 0; x < 8; x += 2, p++) {
                        uint8_t a = (uint8_t)((*p >> 4) * 17), b = (uint8_t)((*p & 15) * 17);
                        inten(tx + x, ty + y, a, a);
                        inten(tx + x + 1, ty + y, b, b);
                    }
        break;
    case 1:   /* I8 */
        for (int ty = 0; ty < h; ty += 4)
            for (int tx = 0; tx < w; tx += 8)
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 8; x++, p++) inten(tx + x, ty + y, *p, *p);
        break;
    case 2:   /* IA4 */
        for (int ty = 0; ty < h; ty += 4)
            for (int tx = 0; tx < w; tx += 8)
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 8; x++, p++) inten(tx + x, ty + y, (uint8_t)((*p & 15) * 17), (uint8_t)((*p >> 4) * 17));
        break;
    case 5:   /* RGB5A3 */
        for (int ty = 0; ty < h; ty += 4)
            for (int tx = 0; tx < w; tx += 4)
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 4; x++, p += 2) {
                        uint8_t c[4];
                        rgb5a3(be16(p), c);
                        put(tx + x, ty + y, c);
                    }
        break;
    case 9:   /* CI8 */
        for (int ty = 0; ty < h; ty += 4)
            for (int tx = 0; tx < w; tx += 8)
                for (int y = 0; y < 4; y++)
                    for (int x = 0; x < 8; x++, p++) {
                        uint8_t c[4] = {0, 0, 0, 0};
                        if (pal) palColor(be16(pal + *p * 2), pfmt, c);
                        put(tx + x, ty + y, c);
                    }
        break;
    case 14:   /* CMPR: 8x8 tiles of four DXT1 blocks */
        for (int ty = 0; ty < h; ty += 8)
            for (int tx = 0; tx < w; tx += 8)
                for (int sb = 0; sb < 4; sb++, p += 8) {
                    uint16_t c0 = be16(p), c1 = be16(p + 2);
                    uint8_t pc[4][4];
                    palColor(c0, 1, pc[0]);
                    palColor(c1, 1, pc[1]);
                    for (int k = 0; k < 3; k++) {
                        if (c0 > c1) {
                            pc[2][k] = (uint8_t)((2 * pc[0][k] + pc[1][k]) / 3);
                            pc[3][k] = (uint8_t)((pc[0][k] + 2 * pc[1][k]) / 3);
                        } else {
                            pc[2][k] = (uint8_t)((pc[0][k] + pc[1][k]) / 2);
                            pc[3][k] = 0;
                        }
                    }
                    pc[2][3] = 255;
                    pc[3][3] = c0 > c1 ? 255 : 0;
                    for (int y = 0; y < 4; y++)
                        for (int x = 0; x < 4; x++)
                            put(tx + (sb & 1) * 4 + x, ty + (sb >> 1) * 4 + y, pc[p[4 + y] >> (6 - 2 * x) & 3]);
                }
        break;
    default:
        break;
    }
    return out;
}

std::string keyName(int w, int h, uint64_t th, int fmt, bool tlut, uint64_t lh) {
    char b[96];
    if (tlut) snprintf(b, sizeof b, "tex1_%dx%d_%016llx_%016llx_%d", w, h, (unsigned long long)th, (unsigned long long)lh, fmt);
    else snprintf(b, sizeof b, "tex1_%dx%d_%016llx_%d", w, h, (unsigned long long)th, fmt);
    return b;
}

bool traceMenu() {
    static bool t = getenv("FE9_TRACE_MENU") != nullptr;
    return t;
}

/* image idx of a TPL file (disc path, LZ10 or not), HD replacement first */
Tex loadTpl(const char* path, int idx, bool white) {
    Tex t;
    std::vector<uint8_t> raw;
    if (!fe9_dvd_read_disc(path, raw)) {
        fprintf(stderr, "fe9-menu: cannot read %s\n", path);
        return t;
    }
    std::vector<uint8_t> b = lz10(raw);
    if (b.size() < 12 || be32(&b[0]) != 0x0020AF30u || (int)be32(&b[4]) <= idx) return t;
    uint32_t ent = be32(&b[8]) + (uint32_t)idx * 8;
    if (ent + 8 > b.size()) return t;
    uint32_t hdr = be32(&b[ent]), ph = be32(&b[ent + 4]);
    if (hdr + 12 > b.size()) return t;
    int h = be16(&b[hdr]), w = be16(&b[hdr + 2]);
    int fmt = (int)be32(&b[hdr + 4]);
    uint32_t data = be32(&b[hdr + 8]);
    size_t n = texBytes(fmt, w, h);
    if (!n || data + n > b.size()) return t;
    const uint8_t* pal = nullptr;
    int pfmt = 2, pcount = 0;
    uint64_t lh = 0;
    bool ci = fmt == 8 || fmt == 9;
    if (ci && ph && ph + 12 <= b.size()) {
        pcount = be16(&b[ph]);
        pfmt = (int)be32(&b[ph + 4]);
        uint32_t pd = be32(&b[ph + 8]);
        if (pd + (size_t)pcount * 2 <= b.size()) pal = &b[pd];
        if (pal && fmt == 9) {   /* tlut hash: the palette entries the image uses (min..max) */
            int mn = 255, mx = 0;
            for (size_t k = 0; k < n; k++) mn = std::min(mn, (int)b[data + k]), mx = std::max(mx, (int)b[data + k]);
            if (mx < pcount) lh = xxh64(pal + mn * 2, (size_t)(mx + 1 - mn) * 2);
        }
    }
    t.w = w, t.h = h;
    std::string key = keyName(w, h, xxh64(&b[data], n), fmt, ci, lh);
    std::string png = fe9_mods_find_texture(key);
    if (!png.empty() && (t.img = loadPng(png))) t.hd = true;
    else {
        t.img = std::make_shared<Img>();
        t.img->w = w, t.img->h = h;
        t.img->px = decodeGX(&b[data], w, h, fmt, white, pal, pfmt);
    }
    if (traceMenu()) fprintf(stderr, "fe9-menu: %s image %d: %s (%s)\n", path, idx, key.c_str(), t.hd ? "HD" : "disc");
    return t;
}

/* ------------------------------------------------------------------ game font */

struct Glyph {
    uint16_t sheet = 0, x = 0, y = 0;
    uint8_t w = 0, h = 0, yo = 0, adv = 0;
    int8_t xo = 0;
};
struct Font {
    bool ok = false;
    int lineH = 21, ascent = 19, sheetW = 256, sheetH = 256;
    std::unordered_map<uint16_t, Glyph> glyphs;
    std::vector<uint8_t> data;   /* decompressed file (sheets decoded on first use) */
    uint32_t texOff = 0, sheetBytes = 0;
    std::vector<Tex> sheets;
    std::vector<bool> tried;
};
Font gFont;

/* Fonts/system.cms: the gcf layout of tools/formats/font.py */
void loadFont() {
    gFont = Font{};
    std::vector<uint8_t> raw;
    if (!fe9_dvd_read_disc("Fonts/system.cms", raw)) return;
    gFont.data = lz10(raw);
    const std::vector<uint8_t>& b = gFont.data;
    if (b.size() < 0x30) return;
    gFont.lineH = be16(&b[8]);
    gFont.ascent = be16(&b[0xC]);
    gFont.sheetBytes = be16(&b[0x16]);
    uint32_t count = be32(&b[0x18]);
    gFont.sheetW = (int)be32(&b[0x1C]);
    gFont.sheetH = be16(&b[0x20]);
    uint32_t go = be16(&b[0x22]);
    gFont.texOff = be32(&b[0x24]);
    if (gFont.texOff > b.size() || count > 256) return;
    for (uint32_t o = go; o + 16 <= gFont.texOff; o += 16) {
        Glyph g;
        uint16_t code = be16(&b[o]);
        if (code >= 0x80) continue;   /* the menu writes ASCII only */
        g.sheet = be16(&b[o + 2]), g.x = be16(&b[o + 4]), g.y = be16(&b[o + 6]);
        g.w = b[o + 8], g.h = b[o + 9], g.xo = (int8_t)b[o + 10], g.yo = b[o + 11], g.adv = b[o + 12];
        gFont.glyphs[code] = g;
    }
    gFont.sheets.assign(count, Tex{});
    gFont.tried.assign(count, false);
    gFont.ok = !gFont.glyphs.empty();
    if (gFont.ascent <= 0 || gFont.ascent > gFont.lineH) gFont.ascent = gFont.lineH * 4 / 5;
    fprintf(stderr, "fe9-menu: font system.cms: %zu glyphs, line %d, %u sheets\n", gFont.glyphs.size(), gFont.lineH, count);
}
const Tex& sheet(int i) {
    static Tex none;
    if (i < 0 || i >= (int)gFont.sheets.size()) return none;
    if (!gFont.tried[i]) {
        gFont.tried[i] = true;
        size_t off = gFont.texOff + (size_t)i * gFont.sheetBytes;
        if (off + gFont.sheetBytes <= gFont.data.size()) {
            Tex t;
            t.w = gFont.sheetW, t.h = gFont.sheetH;
            std::string key = keyName(t.w, t.h, xxh64(&gFont.data[off], gFont.sheetBytes), 0, false, 0);
            std::string png = fe9_mods_find_texture(key);
            std::string half = fe9_mods_find_texture(key + "_mip1");   /* 8x sheet with its 4x level */
            const std::string big = half.empty() ? "" : png;
            if (!half.empty()) png = half;
            if (!png.empty() && (t.img = loadPng(png))) {
                t.hd = true;
                if (!big.empty()) t.img->big = std::make_shared<Fe9Img::Big>(), t.img->big->path = big;
            }
            else {
                t.img = std::make_shared<Img>();
                t.img->w = t.w, t.img->h = t.h;
                t.img->px = decodeGX(&gFont.data[off], t.w, t.h, 0, true);
            }
            gFont.sheets[i] = t;
        }
    }
    return gFont.sheets[i];
}

/* UTF-8 -> the font's ASCII (PoR's US font has no Latin-1 letters) */
std::string toGame(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { o += (char)c; i++; continue; }
        uint32_t cp = 0;
        int n = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
        cp = c & (0xFF >> (n + 1));
        for (int k = 1; k < n && i + k < s.size(); k++) cp = cp << 6 | ((unsigned char)s[i + k] & 0x3F);
        i += n;
        if (cp == 0x2026) o += "...";
        else if (cp == 0x2013 || cp == 0x2014) o += '-';
        else if (cp == 0x2019) o += '\'';
        else if (cp >= 0x300 && cp <= 0x36F) continue;   /* macOS paths: the letter, then its accent */
        else if (cp >= 0xC0 && cp <= 0xFF) o += &"A\0\0A\0\0A\0\0A\0\0A\0\0A\0\0AE\0C\0\0E\0\0E\0\0E\0\0E\0\0I\0\0I\0\0I\0\0I\0\0"
                                                 "D\0\0N\0\0O\0\0O\0\0O\0\0O\0\0O\0\0x\0\0O\0\0U\0\0U\0\0U\0\0U\0\0Y\0\0Th\0ss\0"
                                                 "a\0\0a\0\0a\0\0a\0\0a\0\0a\0\0ae\0c\0\0e\0\0e\0\0e\0\0e\0\0i\0\0i\0\0i\0\0i\0\0"
                                                 "d\0\0n\0\0o\0\0o\0\0o\0\0o\0\0o\0\0/\0\0o\0\0u\0\0u\0\0u\0\0u\0\0y\0\0th\0y\0"[(cp - 0xC0) * 3];
        else o += '?';
    }
    return o;
}
const Glyph* glyph(unsigned char c) {
    auto it = gFont.glyphs.find(c);
    return it == gFont.glyphs.end() ? nullptr : &it->second;
}
float textW(const std::string& g, float sc) {
    float w = 0;
    for (unsigned char c : g) {
        const Glyph* gl = glyph(c);
        w += (gl ? gl->adv : gFont.lineH / 3) * sc;
    }
    return w;
}
std::vector<std::string> wrapText(const std::string& g, float sc, float w) {
    std::vector<std::string> lines;
    std::string cur;
    size_t i = 0;
    while (i <= g.size()) {
        size_t j = g.find(' ', i);
        if (j == std::string::npos) j = g.size();
        std::string word = g.substr(i, j - i);
        std::string trial = cur.empty() ? word : cur + " " + word;
        if (!cur.empty() && textW(trial, sc) > w) {
            lines.push_back(cur);
            cur = word;
        } else {
            cur = trial;
        }
        /* a word wider than the line (a long path): cut it, after a / or \ where one fits */
        while (textW(cur, sc) > w && cur.size() > 1) {
            size_t n = 1;
            while (n < cur.size() && textW(cur.substr(0, n + 1), sc) <= w) n++;
            size_t sep = cur.find_last_of("/\\", n - 1);
            if (sep != std::string::npos && sep + 1 >= n / 2) n = sep + 1;
            lines.push_back(cur.substr(0, n));
            cur = cur.substr(n);
        }
        i = j + 1;
    }
    if (!cur.empty()) lines.push_back(cur);
    return lines;
}
std::string ellipsize(const std::string& g, float sc, float w) {
    if (textW(g, sc) <= w) return g;
    std::string s = g;
    while (!s.empty() && textW(s + "...", sc) > w) s.pop_back();
    return s + "...";
}

/* ------------------------------------------------------------------ draw commands */

/* one frame of the menu in picture units (448 high); replayed to ImGui and kept for screenshots */
struct Cmd {
    enum Kind : uint8_t { Image, Rect, Tri, Line, ClipPush, ClipPop } kind;
    float a[8];
    uint32_t col;              /* IM_COL32 */
    const Tex* tex;            /* Image: for the ImGui upload (valid during the frame only) */
    std::shared_ptr<Img> img;  /* Image: pixels (kept with a screenshot) */
};
struct Frame {
    float picW = 448.f * 4.f / 3.f, picH = 448.f;
    float side = fe9_wide() ? 448.f * 2.f / 9.f : 0.f;   /* 16:9: the picture goes on this far beside the 4:3 part */
    std::vector<Cmd> cmds;
};
std::atomic<const char*> gSelectLabel{nullptr};   /* fe9_gamemenu_select */
std::shared_ptr<Frame> gRec;    /* being recorded */
std::shared_ptr<Frame> gLast;   /* the last complete frame while the menu is drawn */

void cmdImage(const Tex& t, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
              uint32_t col = IM_COL32_WHITE) {
    if (!t || !gRec) return;
    Cmd c{Cmd::Image, {x0, y0, x1, y1, u0 / t.w, v0 / t.h, u1 / t.w, v1 / t.h}, col, &t, t.img};
    gRec->cmds.push_back(std::move(c));
}
void cmdRect(float x0, float y0, float x1, float y1, uint32_t col) {
    if (gRec) gRec->cmds.push_back(Cmd{Cmd::Rect, {x0, y0, x1, y1}, col, nullptr, nullptr});
}
/* darkens the game behind a window: the whole picture, in 16:9 also beside the middle 4:3 part.
   One unit more all around (only black bars there): Aurora rounds the picture's edges to pixels */
void cmdDim(float picW, float picH, float alpha) {
    if (gRec) cmdRect(-gRec->side - 1, -1, picW + gRec->side + 1, picH + 1, IM_COL32(0, 0, 0, (int)alpha));
}
void cmdTri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t col) {
    if (gRec) gRec->cmds.push_back(Cmd{Cmd::Tri, {x0, y0, x1, y1, x2, y2}, col, nullptr, nullptr});
}
void cmdLine(float x0, float y0, float x1, float y1, uint32_t col, float th) {
    if (gRec) gRec->cmds.push_back(Cmd{Cmd::Line, {x0, y0, x1, y1, th}, col, nullptr, nullptr});
}
void cmdClip(float x0, float y0, float x1, float y1) {
    if (gRec) gRec->cmds.push_back(Cmd{Cmd::ClipPush, {x0, y0, x1, y1}, 0, nullptr, nullptr});
}
void cmdUnclip() {
    if (gRec) gRec->cmds.push_back(Cmd{Cmd::ClipPop, {}, 0, nullptr, nullptr});
}

/* the picture's place in the ImGui display (letterboxed 4:3 unless graphics.aspect = stretch) */
struct View { float ox, oy, s, picW; };
View view() {
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    bool stretch = strcmp(fe9_aspect(), "stretch") == 0;
    float want = stretch ? ds.x / std::max(ds.y, 1.f) : 4.f / 3.f;
    float picW = std::min(ds.x, ds.y * want), picH = picW / want;
    if (fe9_wide()) picH = std::min(ds.y, ds.x * 9.f / 16.f), picW = picH * want;   /* the middle 4:3 picture */
    return {(ds.x - picW) * 0.5f, (ds.y - picH) * 0.5f, picH / 448.f, 448.f * want};
}

void emitImGui(const Frame& f) {
    /* Aurora queues the upload of a new ImGui texture; drawn in the frame that created it, the
       GPU texture is still undefined (Vulkan on NVIDIA: a full-screen green flash on every page
       change of the menu). A new texture is drawn from the next frame on. */
    static unsigned sEmit;
    ++sEmit;
    View v = view();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    auto P = [&](float x, float y) { return ImVec2(v.ox + x * v.s, v.oy + y * v.s); };
    for (const Cmd& c : f.cmds) {
        switch (c.kind) {
        case Cmd::Image: {
            Tex* t = const_cast<Tex*>(c.tex);
            const std::shared_ptr<Img> im = levelFor(t->img, v.s * ImGui::GetIO().DisplayFramebufferScale.y);
            const bool big = im != t->img;
            if (im && (!t->id || (big && !t->idBig))) {
                t->id = aurora_imgui_add_texture((uint32_t)im->w, (uint32_t)im->h, im->px.data());
                t->idBig = big;
                t->idFrame = sEmit;
            }
            if (t->id && t->idFrame != sEmit) dl->AddImage(t->id, P(c.a[0], c.a[1]), P(c.a[2], c.a[3]), ImVec2(c.a[4], c.a[5]), ImVec2(c.a[6], c.a[7]), c.col);
            break;
        }
        case Cmd::Rect: dl->AddRectFilled(P(c.a[0], c.a[1]), P(c.a[2], c.a[3]), c.col); break;
        case Cmd::Tri: dl->AddTriangleFilled(P(c.a[0], c.a[1]), P(c.a[2], c.a[3]), P(c.a[4], c.a[5]), c.col); break;
        case Cmd::Line: dl->AddLine(P(c.a[0], c.a[1]), P(c.a[2], c.a[3]), c.col, std::max(1.f, c.a[4] * v.s)); break;
        case Cmd::ClipPush: dl->PushClipRect(P(c.a[0], c.a[1]), P(c.a[2], c.a[3]), true); break;
        case Cmd::ClipPop: dl->PopClipRect(); break;
        }
    }
}

/* CPU painter for screenshots: the frame's commands onto an RGBA picture of w x h */
void blend(uint8_t* d, float r, float g, float b, float a) {
    if (a <= 0.f) return;
    d[0] = (uint8_t)std::clamp(d[0] + (r - d[0]) * a, 0.f, 255.f);
    d[1] = (uint8_t)std::clamp(d[1] + (g - d[1]) * a, 0.f, 255.f);
    d[2] = (uint8_t)std::clamp(d[2] + (b - d[2]) * a, 0.f, 255.f);
}
void sample(const Img& im, float u, float v, float* o) {   /* bilinear, clamped */
    float x = u * im.w - 0.5f, y = v * im.h - 0.5f;
    int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
    float fx = x - x0, fy = y - y0;
    for (int k = 0; k < 4; k++) o[k] = 0;
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            int xx = std::clamp(x0 + i, 0, im.w - 1), yy = std::clamp(y0 + j, 0, im.h - 1);
            float wgt = (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
            const uint8_t* p = &im.px[((size_t)yy * im.w + xx) * 4];
            float a = p[3] / 255.f;   /* premultiplied while filtering */
            o[0] += p[0] * a * wgt, o[1] += p[1] * a * wgt, o[2] += p[2] * a * wgt, o[3] += a * wgt;
        }
    if (o[3] > 0) o[0] /= o[3], o[1] /= o[3], o[2] /= o[3];
}
void composite(const Frame& f, uint8_t* px, unsigned W, unsigned H) {
    float sx = W / (f.picW + 2 * f.side), sy = H / f.picH;
    struct Clip { int x0, y0, x1, y1; };
    std::vector<Clip> clips{{0, 0, (int)W, (int)H}};
    auto colf = [](uint32_t c, int sh) { return (float)((c >> sh) & 0xFF); };
    for (const Cmd& c : f.cmds) {
        const Clip& cl = clips.back();
        float cr = colf(c.col, IM_COL32_R_SHIFT), cg = colf(c.col, IM_COL32_G_SHIFT), cb = colf(c.col, IM_COL32_B_SHIFT),
              ca = colf(c.col, IM_COL32_A_SHIFT) / 255.f;
        switch (c.kind) {
        case Cmd::ClipPush: {
            Clip n{std::max(cl.x0, (int)std::floor((c.a[0] + f.side) * sx)), std::max(cl.y0, (int)std::floor(c.a[1] * sy)),
                   std::min(cl.x1, (int)std::ceil((c.a[2] + f.side) * sx)), std::min(cl.y1, (int)std::ceil(c.a[3] * sy))};
            clips.push_back(n);
            break;
        }
        case Cmd::ClipPop:
            if (clips.size() > 1) clips.pop_back();
            break;
        case Cmd::Rect:
        case Cmd::Image: {
            float X0 = (c.a[0] + f.side) * sx, Y0 = c.a[1] * sy, X1 = (c.a[2] + f.side) * sx, Y1 = c.a[3] * sy;
            if (X1 <= X0 || Y1 <= Y0) break;
            int ix0 = std::max(cl.x0, (int)std::floor(X0)), iy0 = std::max(cl.y0, (int)std::floor(Y0));
            int ix1 = std::min(cl.x1, (int)std::ceil(X1)), iy1 = std::min(cl.y1, (int)std::ceil(Y1));
            const std::shared_ptr<Img> im = levelFor(c.img, sy);
            for (int y = iy0; y < iy1; y++)
                for (int x = ix0; x < ix1; x++) {
                    float cx = x + 0.5f, cy = y + 0.5f;
                    /* coverage of the pixel (soft edges of small pieces) */
                    float cov = std::clamp(std::min(cx - X0 + 0.5f, X1 - cx + 0.5f), 0.f, 1.f) *
                                std::clamp(std::min(cy - Y0 + 0.5f, Y1 - cy + 0.5f), 0.f, 1.f);
                    if (cov <= 0.f) continue;
                    uint8_t* d = px + ((size_t)y * W + x) * 4;
                    if (c.kind == Cmd::Rect) {
                        blend(d, cr, cg, cb, ca * cov);
                        continue;
                    }
                    float u = c.a[4] + (c.a[6] - c.a[4]) * (cx - X0) / (X1 - X0);
                    float v = c.a[5] + (c.a[7] - c.a[5]) * (cy - Y0) / (Y1 - Y0);
                    float s[4];
                    sample(*im, u, v, s);
                    blend(d, s[0] * cr / 255.f, s[1] * cg / 255.f, s[2] * cb / 255.f, s[3] * ca * cov);
                }
            break;
        }
        case Cmd::Tri: {
            float X[3] = {(c.a[0] + f.side) * sx, (c.a[2] + f.side) * sx, (c.a[4] + f.side) * sx}, Y[3] = {c.a[1] * sy, c.a[3] * sy, c.a[5] * sy};
            int ix0 = std::max(cl.x0, (int)std::floor(std::min({X[0], X[1], X[2]})));
            int ix1 = std::min(cl.x1, (int)std::ceil(std::max({X[0], X[1], X[2]})));
            int iy0 = std::max(cl.y0, (int)std::floor(std::min({Y[0], Y[1], Y[2]})));
            int iy1 = std::min(cl.y1, (int)std::ceil(std::max({Y[0], Y[1], Y[2]})));
            float area = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
            if (std::fabs(area) < 1e-3f) break;
            for (int y = iy0; y < iy1; y++)
                for (int x = ix0; x < ix1; x++) {
                    int in = 0;
                    for (int ss = 0; ss < 4; ss++) {   /* 4 samples per pixel */
                        float px_ = x + 0.25f + 0.5f * (ss & 1), py_ = y + 0.25f + 0.5f * (ss >> 1);
                        float w0 = (X[1] - px_) * (Y[2] - py_) - (X[2] - px_) * (Y[1] - py_);
                        float w1 = (X[2] - px_) * (Y[0] - py_) - (X[0] - px_) * (Y[2] - py_);
                        float w2 = (X[0] - px_) * (Y[1] - py_) - (X[1] - px_) * (Y[0] - py_);
                        if ((w0 >= 0 && w1 >= 0 && w2 >= 0) || (w0 <= 0 && w1 <= 0 && w2 <= 0)) in++;
                    }
                    if (in) blend(px + ((size_t)y * W + x) * 4, cr, cg, cb, ca * in / 4.f);
                }
            break;
        }
        case Cmd::Line: {
            float X0 = (c.a[0] + f.side) * sx, Y0 = c.a[1] * sy, X1 = (c.a[2] + f.side) * sx, Y1 = c.a[3] * sy, th = std::max(1.f, c.a[4] * sy);
            int ix0 = std::max(cl.x0, (int)std::floor(std::min(X0, X1) - th)), ix1 = std::min(cl.x1, (int)std::ceil(std::max(X0, X1) + th));
            int iy0 = std::max(cl.y0, (int)std::floor(std::min(Y0, Y1) - th)), iy1 = std::min(cl.y1, (int)std::ceil(std::max(Y0, Y1) + th));
            float dx = X1 - X0, dy = Y1 - Y0, len2 = std::max(dx * dx + dy * dy, 1e-6f);
            for (int y = iy0; y < iy1; y++)
                for (int x = ix0; x < ix1; x++) {
                    float t = std::clamp(((x + 0.5f - X0) * dx + (y + 0.5f - Y0) * dy) / len2, 0.f, 1.f);
                    float ex = X0 + t * dx - (x + 0.5f), ey = Y0 + t * dy - (y + 0.5f);
                    float dist = std::sqrt(ex * ex + ey * ey);
                    float cov = std::clamp(th * 0.5f + 0.5f - dist, 0.f, 1.f);
                    if (cov > 0) blend(px + ((size_t)y * W + x) * 4, cr, cg, cb, ca * cov);
                }
            break;
        }
        }
    }
}

/* ------------------------------------------------------------------ window pieces */

struct Art {
    bool loaded = false;
    Tex top, bottom, side, fill, barEnd, barMid, hand, icons;
    Tex winTop, winBottom, winSide, winFill, plate;   /* the unit menu's window, a name's plate */
    std::string sig;   /* texture switches the art was loaded with */
};
Art gArt;

std::string texSignature() {
    std::string s;
    for (const char* k : {"textures.fonts", "textures.other", "textures.icons", "mods.hd-textures", "mods.sharp-font",
                          "mods.button-icons"}) {
        const char* v = fe9_setting(k);
        s += std::string(v ? v : "") + "|";
    }
    return s + fe9_mods_variant_dir("button-icons");
}
void loadArt() {
    gArt = Art{};
    gArt.sig = texSignature();
    gArt.top = loadTpl("window/xinfo.tpl", 43, false);
    gArt.bottom = loadTpl("window/xinfo.tpl", 44, false);
    gArt.side = loadTpl("window/xinfo.tpl", 45, false);
    gArt.fill = loadTpl("window/xinfo.tpl", 46, false);
    gArt.barEnd = loadTpl("window/xinfo.tpl", 67, true);
    gArt.barMid = loadTpl("window/xinfo.tpl", 68, true);
    gArt.winTop = loadTpl("window/xinfo.tpl", 51, false);
    gArt.winBottom = loadTpl("window/xinfo.tpl", 52, false);
    gArt.winSide = loadTpl("window/xinfo.tpl", 53, false);
    gArt.winFill = loadTpl("window/xinfo.tpl", 54, false);
    gArt.plate = loadTpl("window/xinfo.tpl", 31, false);
    gArt.hand = loadTpl("window/route.tpl", 19, false);
    fe9_cursor_art(gArt.hand.img, gArt.hand.hd);
    gArt.icons = loadTpl("window/icon.tpl", 0, false);
    loadFont();
    gArt.loaded = true;
    fprintf(stderr, "fe9-menu: window art %s%s%s%s, font %s, icons %s\n", gArt.top ? (gArt.top.hd ? "HD" : "disc") : "missing",
            gArt.side ? "" : " (no side)", gArt.fill ? "" : " (no fill)", gArt.hand ? "" : " (no hand)",
            gFont.ok ? (sheet(0).hd ? "HD" : "disc") : "missing", gArt.icons ? (gArt.icons.hd ? "HD" : "disc") : "missing");
}

/* the icon sheet with the player's keys (keyicons.cpp), made anew when they or the device change */
void keyArt() {
    static std::vector<Tex> sSheets;
    auto s = fe9_keyicons_sheet();
    if (!s || !gArt.loaded || gArt.icons.img == s) return;
    auto it = std::find_if(sSheets.begin(), sSheets.end(), [&](const Tex& t) { return t.img == s; });
    if (it == sSheets.end()) it = sSheets.insert(sSheets.end(), Tex{768, 216, true, std::const_pointer_cast<Img>(s)});
    if (!it->id) {   /* its picture is there from the next frame on (emitImGui) */
        if (ImGui::GetCurrentContext() && GImGui->WithinFrameScope) it->id = aurora_imgui_add_texture((uint32_t)s->w, (uint32_t)s->h, s->px.data());
        if (it->id) return;
    }
    gArt.icons = *it;
}

void img(const Tex& t, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
         uint32_t col = IM_COL32_WHITE) {
    cmdImage(t, x0, y0, x1, y1, u0, v0, u1, v1, col);
}

/* text in game codes at top-left x,y; sc = units per font pixel */
void text(float x, float y, float sc, const std::string& g, uint32_t col, bool shadow = true) {
    float base = y + gFont.ascent * sc;
    for (int pass = shadow ? 0 : 1; pass < 2; pass++) {
        float px = x + (pass ? 0.f : sc * 1.1f), py = pass ? 0.f : sc * 1.1f;
        uint32_t c = pass ? col : IM_COL32(20, 0, 8, (int)(((col >> IM_COL32_A_SHIFT) & 0xFF) * 0.8f));
        for (unsigned char ch : g) {
            const Glyph* gl = glyph(ch);
            if (!gl) {
                px += gFont.lineH / 3 * sc;
                continue;
            }
            const Tex& t = sheet(gl->sheet);
            if (t && gl->w && gl->h) {
                float gx = px + gl->xo * sc, gy = base + py - gl->yo * sc;
                cmdImage(t, gx, gy, gx + gl->w * sc, gy + gl->h * sc, gl->x, gl->y, gl->x + gl->w, gl->y + gl->h, c);
            }
            px += gl->adv * sc;
        }
    }
}

/* the map menu's window, any size (picture units) */
void frame(float x0, float y0, float x1, float y1) {
    const float oh = 24.f;   /* ornament height */
    /* fill: inside the double lines, translucent over the game picture like the map menu's */
    /* the game's window style 0 draws this fill with alpha 0xB3 (fn_8008C1D8: fn_80007698(0xB3));
       over a whole-screen panel that lets the map's own windows show through the text, so the
       panel is denser (0xE0) and the picture behind it is dimmed. The texture's lighter edges
       keep their own width (40 units each side), only the even middle stretches. */
    const uint32_t kFill = IM_COL32(255, 255, 255, 0xE0);
    float fx0 = x0 + 2, fx1 = x1 - 2, fy0 = y0 + 11, fy1 = y1 - 11;
    if (gArt.fill && fx1 - fx0 > 112) {
        img(gArt.fill, fx0, fy0, fx0 + 40, fy1, 0, 0, 40, 8, kFill);
        img(gArt.fill, fx0 + 40, fy0, fx1 - 40, fy1, 40, 0, 72, 8, kFill);
        img(gArt.fill, fx1 - 40, fy0, fx1, fy1, 72, 0, 112, 8, kFill);
    } else if (gArt.fill) img(gArt.fill, fx0, fy0, fx1, fy1, 0, 0, 112, 8, kFill);
    else cmdRect(fx0, fy0, fx1, fy1, IM_COL32(40, 4, 16, 0xE0));
    if (gArt.side) {
        img(gArt.side, x0, y0 + oh, x0 + 8, y1 - oh, 0, 0, 8, 8);
        img(gArt.side, x1 - 8, y0 + oh, x1, y1 - oh, 8, 0, 0, 8);
    }
    /* a..ca and cb..b hold only the straight double line (stretched); 0..a, b..120 the ends,
       ca..cb the centre piece, kept at its size in the middle */
    auto orn = [&](const Tex& t, float ya, float yb, float a, float ca, float cb, float b) {
        if (!t) return;
        float cx = (x0 + x1) * 0.5f;
        if (x1 - x0 < 120) {
            img(t, x0, ya, x1, yb, 0, 0, 120, 24);
            return;
        }
        float cl = cx - (cb - ca) * 0.5f, cr = cx + (cb - ca) * 0.5f;
        img(t, x0, ya, x0 + a, yb, 0, 0, a, 24);
        img(t, x0 + a, ya, cl, yb, a, 0, ca, 24);
        img(t, cl, ya, cr, yb, ca, 0, cb, 24);
        img(t, cr, ya, x1 - (120 - b), yb, cb, 0, b, 24);
        img(t, x1 - (120 - b), ya, x1, yb, b, 0, 120, 24);
    };
    /* top: straight x 24..35 and 84..95; bottom: 28..31 and 84..91 (xinfo.tpl 43 / 44) */
    orn(gArt.top, y0, y0 + oh, 24, 36, 84, 96);
    orn(gArt.bottom, y1 - oh, y1, 28, 32, 84, 92);
}
/* the selected row's highlight: bar end (fades in), middle, mirrored end */
void bar(float x0, float y0, float x1, float y1, uint32_t col) {
    if (!gArt.barEnd || !gArt.barMid) {
        cmdRect(x0, y0, x1, y1, col);
        return;
    }
    float h = y1 - y0, ew = h * 40.f / 24.f;
    if (ew * 2 > x1 - x0) ew = (x1 - x0) * 0.5f;
    img(gArt.barEnd, x0, y0, x0 + ew, y1, 0, 0, 40, 24, col);
    img(gArt.barMid, x0 + ew, y0, x1 - ew, y1, 0, 0, 8, 24, col);
    img(gArt.barEnd, x1 - ew, y0, x1, y1, 40, 0, 0, 24, col);
}
/* button glyph of the icon sheet (row 1, 24-px cells) */
enum { IC_A = 7, IC_B = 8, IC_X = 11, IC_STICK_V = 21, IC_STICK_H = 22 };
float icon(int col, float x, float y, float sz, uint32_t tint = IM_COL32_WHITE) {
    if (!gArt.icons) return 0;
    img(gArt.icons, x, y, x + sz, y + sz, col * 24.f, 24.f, col * 24.f + 24.f, 48.f, tint);
    return sz;
}

/* ------------------------------------------------------------------ sounds */

void sound(const char* name) {
    static std::map<std::string, char*> names;   /* copies in game memory, like the game's own names */
    auto it = names.find(name);
    if (it == names.end()) {
        size_t n = strlen(name) + 1;
        char* d = (char*)fe9_alloc(n, 4);
        if (!d) return;
        memcpy(d, name, n);
        it = names.emplace(name, d).first;
    }
    fn_801475FC(it->second, 100);
}

/* ------------------------------------------------------------------ pages */

struct Page {
    const char* title;
    void (*build)(GRows&);
};
void rowsSpeed(GRows& r) {
    fe9_rows_turbo(r);
    fe9_rows_encounter(r);
    fe9_rows_tempo(r);
    fe9_rows_text(r);
}
void rowsMain(GRows& r);
const Page kPages[] = {
    {"Mod Settings", rowsMain},
    {"Graphics", fe9_rows_graphics},
    {"Textures", fe9_rows_textures},
    {"Mods", fe9_rows_mods},
    {"Speed", rowsSpeed},
    {"Rewind and Checkpoints", fe9_rows_rewind},
    {"Game Rules", fe9_rows_rules},
    {"Extras", fe9_rows_extras},
    {"Controls", fe9_rows_controls},
    {"Battle Models Settings", fe9_rows_battle_models},
    {"Saves", fe9_rows_saves},
    {"Restart Chapter", fe9_rows_restart},
    {"Change Control", fe9_rows_control_edit},
    {"Updates", fe9_rows_updates},
};
constexpr int kNumPages = sizeof kPages / sizeof kPages[0];
enum { P_MAIN = 0 };

int gPage;
int gSel[kNumPages];
float gScroll[kNumPages];
std::vector<int> gStack;
bool gClassic;
bool gWasOpen;
uint32_t gPrev;
int gRepeatAct = -1, gRepeatFrames;
int gOpenHow;
int gAnim;   /* frames since open (fade/slide in) */

/* controller as the menu reads it (fe9_gamemenu_pad -> frame) */
enum { A_UP, A_DOWN, A_LEFT, A_RIGHT, A_CONFIRM, A_CANCEL };
std::atomic<uint32_t> gPadNow{0}, gPadSeen{0};

int pageIndex(const char* title) {
    for (int i = 0; i < kNumPages; i++)
        if (strcasecmp(kPages[i].title, title) == 0) return i;
    return -1;
}
void go(int page) {
    if (page < 0) return;
    gStack.push_back(gPage);
    gPage = page;
    sound("SFX_SYS_SELECT1");
}
void rowsMain(GRows& r) {
    auto sec = [&](const char* page, const char* help) { r.push_back(grow_section(page, page, help)); };
    sec("Graphics", "Resolution, aspect ratio, anti-aliasing, VSync.");
    sec("Textures", "HD textures, your own HD texture folder, the sharp font and the button icons.");
    sec("Mods", "Installed mods, battle models, the danger zone of the enemies, building mods from your disc.");
    if (fe9_mods_outdated()) r.back().names = {"Rebuild"};
    sec("Speed", "Turbo key, the speed of battles, enemy phases and level-ups, instant text and auto-advance.");
    sec("Rewind and Checkpoints", "Undo your last actions on the map, or save any moment of a chapter and load it later.");
    sec("Restart Chapter", "Start this chapter again from the battle preparations or the base.");
    sec("Game Rules", "How level-ups decide stat gains.");
    sec("Extras", "Everything unlocked, the difficulty Maniac, Japanese movie voices.");
    sec("Controls", "Keys, mouse and controller buttons, the mouse pointer, how the camera moves.");
    sec("Saves", "Export your saves, import saves from a file or from Dolphin.");
    const std::string update = fe9_update_value();
    sec("Updates", update.empty() ? "Look for a newer version of the game and install it."
                           : "There is a newer version of the game: see what is new and install it.");
    if (!update.empty()) r.back().names = {update};
    r.push_back(grow_action("Advanced View", [] {
        gClassic = true;
        sound("SFX_SYS_SELECT1");
    }, "Every setting in one window for mouse and keyboard."));
    static uint64_t asked;   /* once more within five seconds */
    const bool sure = SDL_GetTicks() - asked < 5000 && asked;
    r.push_back(grow_action(sure ? "Quit Game: are you sure?" : "Quit Game", [sure] {
        sound("SFX_SYS_SELECT1");
        if (!sure) {
            asked = SDL_GetTicks();
            return;
        }
        fprintf(stderr, "fe9-menu: quit\n");
        SDL_Event e{};
        e.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&e);
    }, "Closes the game. What you have not saved is lost."));
}

void closeMenu() {
    if (fe9_mods_settings_open()) fe9_mods_menu_toggle();
}

bool edge(uint32_t now, int a) { return (now & (1u << a)) && !(gPrev & (1u << a)); }

/* FE9_MENU_PAGE=<title>: page at open (screenshots) */
void envPage() {
    const char* p = getenv("FE9_MENU_PAGE");
    if (!p || !*p) return;
    int i = pageIndex(p);
    if (i > 0) {
        gStack.assign(1, P_MAIN);
        gPage = i;
    }
}

bool selectable(const GRow& r) { return r.kind != GRow::Info || r.scroll; }
int firstSel(const GRows& rows) {
    for (int i = 0; i < (int)rows.size(); i++)
        if (selectable(rows[i])) return i;
    return 0;
}
int step(const GRows& rows, int sel, int d) {
    int n = (int)rows.size();
    for (int k = 1; k <= n; k++) {
        int i = ((sel + d * k) % n + n) % n;
        if (selectable(rows[i])) return i;
    }
    return sel;
}

/* change the value of a row by d (-1/+1, 0 = Confirm: next value); true if it changed */
bool change(GRow& r, int d) {
    if (!r.enabled) return false;
    if (r.kind == GRow::Toggle) {
        int v = d > 0 ? 1 : 0;
        if (d == 0) v = !r.cur;
        if (v == r.cur) return false;
        if (r.set) r.set(v);
        return true;
    }
    if (r.kind == GRow::Choice && !r.names.empty()) {
        int n = (int)r.names.size();
        int v = d == 0 ? (r.cur + 1) % n : std::clamp(r.cur + d, 0, n - 1);
        if (v == r.cur) return false;
        if (r.set) r.set(v);
        return true;
    }
    return false;
}
void activate(GRow& r) {
    if (!r.enabled) {
        sound("SFX_SYS_MISS1");
        return;
    }
    switch (r.kind) {
    case GRow::Section:
    case GRow::Action:
        if (r.act) r.act();
        break;
    case GRow::Toggle:
    case GRow::Choice:
        if (change(r, 0)) sound("SFX_SYS_SELECT1");
        break;
    default:
        break;
    }
}
void back() {
    sound("SFX_SYS_CANCEL1");
    if (gStack.empty()) {
        closeMenu();
        return;
    }
    gPage = gStack.back();
    gStack.pop_back();
}

/* ------------------------------------------------------------------ frame */

struct Rect {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool has(float x, float y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; }
};
Rect gHintBack, gHintOk;   /* the menu's prompts as last drawn */

const uint32_t kWhite = IM_COL32(255, 255, 255, 255), kGrey = IM_COL32(160, 150, 150, 255),
               kGold = IM_COL32(246, 226, 160, 255), kWarn = IM_COL32(255, 190, 110, 255),
               kDim = IM_COL32(215, 205, 200, 255), kLine = IM_COL32(190, 190, 200, 110),
               kBar = IM_COL32(255, 222, 200, 64);

/* the prompts at the bottom of a window, centred on cx; where those for B and A are */
struct Prompt { int ic; const char* t; };
void hintRow(const std::vector<Prompt>& hs, float cx, float y, Rect& back, Rect& ok) {
    const float isz = 20, hsc = 0.85f;
    float tw = 0;
    for (const Prompt& h : hs) tw += isz + 3 + textW(h.t, hsc) + 12;
    float x = cx - tw * 0.5f;
    back = ok = {};
    for (const Prompt& h : hs) {
        const float from = x;
        x += icon(h.ic, x, y, isz) + 3;
        text(x, y + (isz - gFont.lineH * hsc) * 0.5f, hsc, h.t, kWhite);
        x += textW(h.t, hsc) + 12;
        if (h.ic == IC_B) back = {from - 6, y - 4, x - 6, y + isz + 4};
        if (h.ic == IC_A) ok = {from - 6, y - 4, x - 6, y + isz + 4};
    }
}

/* input = false: draw only (the second pass of a frame that changed the page) */
void drawAndHandle(bool ui, bool input = true) {
    GRows rows;
    kPages[gPage].build(rows);
    if (rows.empty()) rows.push_back(grow_info("(nothing here)"));
    int& sel = gSel[gPage];
    if (const char* want = gSelectLabel.exchange(nullptr))
        for (int i = 0; i < (int)rows.size(); i++)
            if (selectable(rows[i]) && rows[i].label == want) sel = i;
    if (sel < 0 || sel >= (int)rows.size() || !selectable(rows[sel])) sel = firstSel(rows);

    /* ---- input: controller with auto-repeat for the directions ---- */
    uint32_t now = input ? gPadNow.load() | gPadSeen.exchange(0) : gPrev;
    if (gAnim == 0) gPrev = now;   /* whatever opened the menu is not a press inside it */
    float mU, mV, mCU, mCV;
    int mMoved, mClick, mRClick, mWheel;
    const bool behind = fe9_mods_window_open() != 0;   /* a window over the menu has the mouse */
    if (!behind) fe9_mouse_take_menu(&mU, &mV, &mMoved, &mClick, &mCU, &mCV, &mRClick, &mWheel);
    if (behind || gAnim == 0 || !input) mMoved = mClick = mRClick = mWheel = 0;   /* a resting pointer selects nothing */
    int dir = 0;
    if (input) {
        static const int kDirs[4] = {A_UP, A_DOWN, A_LEFT, A_RIGHT};
        int held = -1;
        for (int a : kDirs)
            if (now & (1u << a)) held = a;
        for (int a : kDirs)
            if (edge(now, a)) held = a, gRepeatAct = a, gRepeatFrames = 0, dir = a + 1;
        if (!dir && held >= 0 && held == gRepeatAct) {
            gRepeatFrames++;
            if (gRepeatFrames >= 20 && (gRepeatFrames - 20) % 5 == 0) dir = held + 1;
        }
        if (held < 0) gRepeatAct = -1;
    }
    int oldSel = sel;
    int oldPage = gPage;
    if (dir == A_UP + 1) sel = step(rows, sel, -1);
    else if (dir == A_DOWN + 1) sel = step(rows, sel, 1);
    else if (dir == A_LEFT + 1 || dir == A_RIGHT + 1) {
        if (change(rows[sel], dir == A_LEFT + 1 ? -1 : 1)) sound("SFX_SYS_CURSOR_WINDOW_MOVE1");
    }
    if (edge(now, A_CANCEL) || mRClick) back();
    else if (edge(now, A_CONFIRM)) activate(rows[sel]);
    if (sel != oldSel) sound("SFX_SYS_CURSOR_WINDOW_MOVE1");
    gPrev = now;
    if (gPage != oldPage || !fe9_mods_settings_open() || gClassic) return;   /* the caller draws the new page */

    /* ---- layout (picture units, 448 high) ---- */
    View v = ui ? view() : View{0, 0, 1, 448.f * 4.f / 3.f};
    gRec->picW = v.picW;
    float picW = v.picW, picH = 448.f;
    float wU = std::min(picW - 60.f, 500.f), hU = std::min(picH - 24.f, 420.f);
    float x0 = (picW - wU) * 0.5f, x1 = x0 + wU, y0 = (picH - hU) * 0.5f, y1 = y0 + hU;
    float sc = 1.0f;   /* the map menu's text size */
    float rowH = gFont.lineH * sc + 5;
    float titleY = y0 + 18;
    float rowTop = titleY + gFont.lineH * 1.15f + 12;
    float helpSc = 0.85f;
    int helpLines = 2;   /* as many as the page's longest help needs (up to 4), the same for all its rows */
    for (const GRow& r : rows)
        helpLines = std::max(helpLines, (int)wrapText(toGame(r.help), helpSc, x1 - x0 - 64).size());
    helpLines = std::min(helpLines, 4);
    float hintY = y1 - 22 - 20;
    float helpY = hintY - 8 - helpLines * gFont.lineH * helpSc;
    float rowBot = helpY - 8;
    float labelX = x0 + 46, valR = x1 - 28;
    /* value column: as wide as the longest value of the page (plus the arrows) */
    float valW = 0;
    for (const GRow& r : rows)
        if (r.kind != GRow::Info)
            for (const std::string& n : r.names) valW = std::max(valW, textW(toGame(n), sc));
    valW = std::clamp(valW + 40, wU * 0.22f, wU * 0.46f);

    /* row heights (notes wrap over several lines) */
    float isc = 0.85f;
    std::vector<std::vector<std::string>> lines(rows.size());
    std::vector<float> rh(rows.size());
    for (size_t i = 0; i < rows.size(); i++) {
        const GRow& r = rows[i];
        std::string g = toGame(r.label);
        if (r.kind == GRow::Info) {
            lines[i] = wrapText(g, isc, valR - labelX);
            rh[i] = lines[i].size() * gFont.lineH * isc + 3;
        } else {
            lines[i] = {g};
            rh[i] = rowH;
        }
    }
    /* scroll so the selection is visible */
    float area = rowBot - rowTop;
    float total = 0;
    std::vector<float> ry(rows.size());
    for (size_t i = 0; i < rows.size(); i++) ry[i] = total, total += rh[i];
    float& scroll = gScroll[gPage];
    float selTop = ry[sel], selBot = ry[sel] + rh[sel];
    for (int k = sel + 1; k < (int)rows.size() && rows[k].kind == GRow::Info && selBot - selTop < area * 0.5f; k++) selBot += rh[k];
    if (sel == firstSel(rows)) selTop = 0;   /* the notes above the first entry */
    if (selTop < scroll) scroll = selTop;
    if (selBot > scroll + area) scroll = selBot - area;
    scroll = std::clamp(scroll, 0.f, std::max(0.f, total - area));

    /* ---- mouse (mouse.cpp, window and FE9_PAD_CTL alike): hover selects, a click opens /
       toggles, a click on a value arrow steps it, the wheel steps, right click = back ---- */
    {
        float mx = mU * picW, my = mV * picH, cx = mCU * picW, cy = mCV * picH;
        auto rowAt = [&](float x, float y) {
            if (x < x0 || x > x1 || y < rowTop || y > rowBot) return -1;
            for (size_t i = 0; i < rows.size(); i++) {
                float t = rowTop + ry[i] - scroll;
                if (y >= t && y < t + rh[i] && selectable(rows[i])) return (int)i;
            }
            return -1;
        };
        int hover = rowAt(mx, my);
        if (hover >= 0 && mMoved && hover != sel) {
            sel = hover;
            sound("SFX_SYS_CURSOR_WINDOW_MOVE1");
        }
        const bool onBack = mClick && gHintBack.has(cx, cy);
        int hit = !mClick ? -1 : gHintOk.has(cx, cy) ? sel : rowAt(cx, cy);
        if (mClick && traceMenu()) fprintf(stderr, "fe9-menu: click at %.0f,%.0f row %d\n", cx, cy, hit);
        if (hit >= 0) {
            GRow& r = rows[hit];
            sel = hit;
            /* the value column: the left / right arrows step, the value itself steps forward */
            bool onLeft = cx >= valR - valW - 16 && cx < valR - valW + 22;
            bool onRight = cx > valR - 22 && cx <= valR + 16;
            if ((r.kind == GRow::Choice || r.kind == GRow::Toggle) && (onLeft || onRight)) {
                if (change(r, onLeft ? -1 : 1)) sound("SFX_SYS_CURSOR_WINDOW_MOVE1");
            } else {
                activate(r);
            }
        } else if (onBack || (mClick && (cx < x0 || cx > x1 || cy < y0 || cy > y1))) {
            back();   /* the Back prompt, a click outside the window: back / close */
        } else if (mClick && cy < rowTop && cy >= y0 && scroll > 0.5f) {
            sel = step(rows, sel, -1), sound("SFX_SYS_CURSOR_WINDOW_MOVE1");   /* the scroll marks */
        } else if (mClick && cy > rowBot && cy < helpY - 4 && scroll < total - area - 0.5f) {
            sel = step(rows, sel, 1), sound("SFX_SYS_CURSOR_WINDOW_MOVE1");
        }
        for (int k = 0; k < std::abs(mWheel); k++) {
            int ns = step(rows, sel, mWheel > 0 ? -1 : 1);
            if (ns != sel) sel = ns, sound("SFX_SYS_CURSOR_WINDOW_MOVE1");
        }
        if (gPage != oldPage || !fe9_mods_settings_open() || gClassic) return;
        /* keep the selection visible after a wheel step */
        selTop = ry[sel], selBot = ry[sel] + rh[sel];
        if (sel == firstSel(rows)) selTop = 0;
        if (selTop < scroll) scroll = selTop;
        if (selBot > scroll + area) scroll = selBot - area;
        scroll = std::clamp(scroll, 0.f, std::max(0.f, total - area));
    }

    /* ---- draw ---- */
    float fade = std::min(1.f, (gAnim + 1) / 8.f);
    cmdDim(picW, picH, 140 * fade);
    float slide = (1.f - fade) * 10;
    y0 += slide, y1 += slide, rowTop += slide, rowBot += slide, helpY += slide, titleY += slide, hintY += slide;
    frame(x0, y0, x1, y1);

    {   /* title */
        std::string t = toGame(kPages[gPage].title);
        float tsc = 1.1f;
        text((x0 + x1) * 0.5f - textW(t, tsc) * 0.5f, titleY, tsc, t, kGold);
        float ly = rowTop - 6;
        cmdLine(x0 + 26, ly, x1 - 26, ly, kLine, 0.8f);
    }
    cmdClip(x0, rowTop - 2, x1, rowBot + 2);
    for (size_t i = 0; i < rows.size(); i++) {
        const GRow& r = rows[i];
        float top = rowTop + ry[i] - scroll;
        if (top < rowTop - 1 || top + rh[i] > rowBot + 1) continue;   /* whole rows only */
        bool on = (int)i == sel;
        if (r.kind == GRow::Info) {
            for (size_t k = 0; k < lines[i].size(); k++)
                text(labelX, top + k * gFont.lineH * isc, isc, lines[i][k], r.warn ? kWarn : on ? kWhite : kGrey);
            continue;
        }
        if (on) bar(x0 + 22, top, x1 - 12, top + rowH, kBar);
        float ty = top + (rowH - gFont.lineH * sc) * 0.5f;
        uint32_t lc = !r.enabled ? kGrey : kWhite;
        const float lx = labelX + r.indent * 22.f;
        float lw = (r.names.empty() ? valR - labelX : valR - labelX - valW - 8) - (lx - labelX);
        text(lx, ty, sc, ellipsize(lines[i][0], sc, lw), lc);
        if (r.kind == GRow::Toggle || r.kind == GRow::Choice) {
            std::string val = toGame(r.cur >= 0 && r.cur < (int)r.names.size() ? r.names[r.cur] : "");
            val = ellipsize(val, sc, valW - 24);
            float vw = textW(val, sc);
            float cx = valR - valW * 0.5f;
            text(cx - vw * 0.5f, ty, sc, val, !r.enabled ? kGrey : on ? kGold : kDim);
            if (on && r.enabled) {   /* arrows like the game's option screen */
                float ay = top + rowH * 0.5f, as = 4.5f;
                int n = (int)r.names.size();
                bool canL = r.cur > 0, canR = r.kind == GRow::Toggle ? r.cur < 1 : r.cur < n - 1;
                uint32_t off = IM_COL32(246, 226, 160, 60);
                float lx = valR - valW + 3, rx = valR - 3;
                cmdTri(lx, ay, lx + as * 1.4f, ay - as, lx + as * 1.4f, ay + as, canL ? kGold : off);
                cmdTri(rx, ay, rx - as * 1.4f, ay - as, rx - as * 1.4f, ay + as, canR ? kGold : off);
            }
        } else if (!r.names.empty()) {   /* Section / Action with a value: right-aligned */
            float right = valR - (r.kind == GRow::Section ? 14 : 3);
            std::string val = ellipsize(toGame(r.names[0]), sc, valW - 24);
            text(right - textW(val, sc), ty, sc, val, !r.enabled ? kGrey : on ? kGold : kDim);
        }
        if (r.kind == GRow::Section) {
            float ay = top + rowH * 0.5f, as = 4.f, rx = valR - 3;
            cmdTri(rx, ay, rx - as * 1.3f, ay - as, rx - as * 1.3f, ay + as, on ? kGold : IM_COL32(210, 200, 190, 120));
        }
    }
    cmdUnclip();
    /* the gauntlet, bobbing like the game's (outside the clip: it overlaps the window's edge) */
    {
        float top = rowTop + ry[sel] - scroll;
        if (gArt.hand && top >= rowTop - 1 && top + rh[sel] <= rowBot + 1) {
            float hs = 40;   /* the texture at the game's own size */
            float bob = std::sin(gAnim * 0.16f) * 2.5f;
            float hx = x0 - 14 + bob, hy = top + rowH * 0.5f - hs * 0.45f;
            img(gArt.hand, hx, hy, hx + hs, hy + hs, 0, 0, 40, 40);
        }
    }
    /* scroll marks */
    if (scroll > 0.5f) {
        float cx = (x0 + x1) * 0.5f, y = rowTop - 1;
        cmdTri(cx, y - 5, cx - 6, y + 1, cx + 6, y + 1, kGold);
    }
    if (scroll < total - area - 0.5f) {
        float cx = (x0 + x1) * 0.5f, y = rowBot + 1;
        cmdTri(cx, y + 5, cx - 6, y - 1, cx + 6, y - 1, kGold);
    }
    {   /* help text of the selection */
        float ly = helpY - 5;
        cmdLine(x0 + 26, ly, x1 - 26, ly, kLine, 0.8f);
        std::vector<std::string> hl = wrapText(toGame(rows[sel].help), helpSc, x1 - x0 - 64);
        for (size_t k = 0; k < hl.size() && k < (size_t)helpLines; k++)
            text(x0 + 32, helpY + k * gFont.lineH * helpSc, helpSc, hl[k], kDim);
    }
    {   /* button hints, as in the game's help bars */
        const GRow& r = rows[sel];
        std::vector<Prompt> hs;
        hs.push_back({IC_STICK_V, "Select"});
        if (r.kind == GRow::Choice || r.kind == GRow::Toggle) hs.push_back({IC_STICK_H, "Change"});
        hs.push_back({IC_B, gStack.empty() ? "Close" : "Back"});
        if (r.kind == GRow::Section) hs.push_back({IC_A, "Open"});
        else if (r.kind == GRow::Action && r.enabled) hs.push_back({IC_A, "Confirm"});
        hintRow(hs, (x0 + x1) * 0.5f, hintY, gHintBack, gHintOk);
    }
}

} // namespace

/* ------------------------------------------------------------------ row helpers */

GRow grow_info(const std::string& t, bool warn) {
    GRow r;
    r.kind = GRow::Info;
    r.label = t;
    r.warn = warn;
    return r;
}
GRow grow_toggle(const std::string& label, const char* key, const std::string& help, int def) {
    GRow r;
    r.kind = GRow::Toggle;
    r.label = label;
    r.names = {"Off", "On"};
    r.cur = fe9_setting_bool(key, def) ? 1 : 0;
    std::string k = key;
    r.set = [k](int v) {
        fe9_setting_set(k.c_str(), v ? "on" : "off");
        fe9_mods_settings_changed();
    };
    r.help = help;
    return r;
}
GRow grow_choice(const std::string& label, const char* key, std::vector<std::string> vals, std::vector<std::string> names,
                 const std::string& help, const char* def) {
    GRow r;
    r.kind = GRow::Choice;
    r.label = label;
    std::string cur = fe9_setting_str(key, def ? def : vals.empty() ? "" : vals[0].c_str());
    r.cur = 0;
    for (size_t i = 0; i < vals.size(); i++)
        if (vals[i] == cur) r.cur = (int)i;
    r.names = std::move(names);
    std::string k = key;
    r.set = [k, vals](int i) {
        if (i < 0 || i >= (int)vals.size()) return;
        fe9_setting_set(k.c_str(), vals[i].c_str());
        fe9_mods_settings_changed();
    };
    r.help = help;
    return r;
}
GRow grow_action(const std::string& label, std::function<void()> act, const std::string& help) {
    GRow r;
    r.kind = GRow::Action;
    r.label = label;
    r.act = std::move(act);
    r.help = help;
    return r;
}
GRow grow_section(const std::string& label, const char* page, const std::string& help) {
    GRow r;
    r.kind = GRow::Section;
    r.label = label;
    int p = pageIndex(page);
    r.act = [p] { go(p); };
    r.help = help;
    return r;
}

/* ------------------------------------------------------------------ screenshots */

std::shared_ptr<void> fe9_overlay_capture(void) { return gLast; }
void fe9_overlay_composite(const std::shared_ptr<void>& cmds, uint8_t* rgba, unsigned w, unsigned h) {
    if (cmds) composite(*std::static_pointer_cast<Frame>(cmds), rgba, w, h);
}

extern "C" {

int fe9_gamemenu_classic(void) { return gClassic ? 1 : 0; }
void fe9_gamemenu_set_classic(int on) { gClassic = on != 0; }
void fe9_gamemenu_opened(int how) { gOpenHow = how; }
void fe9_gamemenu_select(const char* label) { gSelectLabel = label; }

/* PADRead (game thread): the controller -> the menu's actions; blank for the game while a menu
   is open and after it closed until every button is up */
static bool sAfter;   /* the menu closed, buttons still held: the game gets nothing yet */
/* the controller as the menus read it: bits 0 up, 1 down, 2 left, 3 right, 4 confirm, 5 cancel
   (held now, plus presses since the last call); for the rewind window (mods.cpp) */
uint32_t fe9_gamemenu_pad_actions(void) { return gPadNow.load() | gPadSeen.exchange(0); }
int fe9_gamemenu_blocking(void) { return fe9_mods_menu_open() || sAfter ? 1 : 0; }

int fe9_gamemenu_pad(void* status) {
    struct PADStatus {
        uint16_t button;
        int8_t stickX, stickY, substickX, substickY;
        uint8_t triggerLeft, triggerRight, analogA, analogB;
        int8_t err;
    };
    PADStatus* s = (PADStatus*)status;
    uint32_t a = 0;
    if ((s->button & 0x0008) || s->stickY > 40) a |= 1u << A_UP;
    if ((s->button & 0x0004) || s->stickY < -40) a |= 1u << A_DOWN;
    if ((s->button & 0x0001) || s->stickX < -40) a |= 1u << A_LEFT;
    if ((s->button & 0x0002) || s->stickX > 40) a |= 1u << A_RIGHT;
    if (s->button & 0x0100) a |= 1u << A_CONFIRM;
    if (s->button & 0x0200) a |= 1u << A_CANCEL;
    bool any = s->button || std::abs(s->stickX) > 20 || std::abs(s->stickY) > 20 || std::abs(s->substickX) > 20 ||
               std::abs(s->substickY) > 20 || s->triggerLeft > 40 || s->triggerRight > 40;
    gPadNow = a;
    gPadSeen |= a;
    if (fe9_mods_menu_open() || (sAfter && any)) {
        sAfter = true;
        uint8_t err = (uint8_t)s->err;
        memset(s, 0, sizeof *s);
        s->err = (int8_t)err;
        return 1;
    }
    sAfter = false;
    return 0;
}

/* ---- prompts over the game: what to press for a control, in the look the player uses ---- */
static View gView;   /* of the overlay being made */
static void overlayBegin(int drawUi) {
    if (!gArt.loaded || gArt.sig != texSignature()) loadArt();
    gRec = std::make_shared<Frame>();
    gView = drawUi ? view() : View{0, 0, 1, 448.f * 4.f / 3.f};
    gRec->picW = gView.picW;
}
static void overlayEnd(int drawUi) {
    if (drawUi) emitImGui(*gRec);
    if (gLast) gLast->cmds.insert(gLast->cmds.end(), gRec->cmds.begin(), gRec->cmds.end());   /* screenshots */
    else gLast = gRec;
    gRec = nullptr;
}
static bool hints(const char* least) {   /* input.hints = all | game | off: at least this much */
    const char* v = fe9_setting_str("input.hints", "all");
    return strcmp(v, "off") != 0 && (strcmp(least, "game") == 0 || strcmp(v, "game") != 0);
}
static const char* const kBarEnv = getenv("FE9_BATTLE_BAR");   /* scripted runs: 0 | 1 | pad (its icons) */
/* keys and mouse buttons, not a controller's */
static bool promptKeys() { return !(kBarEnv && *kBarEnv == 'p') && (fe9_input_by_key() || fe9_keyicons_shown()); }
/* one input h units high: name as fe9_input_prompt (keys) or fe9_input_prompt_pad says; its width */
static float cap(const std::string& name, bool keys, float x, float y, float h, uint32_t tint, bool draw, bool wide = true) {
    static std::map<std::string, Tex> sPics;
    const float s = gView.s > 1 ? gView.s : 3.f;
    const int px = std::max(8, (int)std::lround(h * s / 2) * 2);
    if (!keys && fe9_mods_variant_dir("button-icons").empty()) {   /* the game's own GameCube buttons */
        static const std::pair<const char*, int> kSheet[] = {{"south", IC_A}, {"east", IC_B}, {"west", IC_X}, {"north", 10}, {"start", 18}};
        for (auto& [role, col] : kSheet)
            if (name == role) return draw ? icon(col, x, y, h, tint) : h;
    }
    Tex& t = sPics[(keys ? wide ? "K" : "k" : fe9_mods_variant_dir("button-icons") + fe9_input_pad_style()) + "|" + name + "|" + std::to_string(px)];
    if (!t.w) {
        t.img = std::const_pointer_cast<Img>(keys ? fe9_key_picture(name, px, wide) : fe9_pad_picture(name, px));
        t.w = t.img ? t.img->w : 1, t.h = t.img ? t.img->h : 1;
    }
    if (t) {   /* pixel for pixel */
        const float w = t.w / s;
        if (draw) {
            const float X = (std::round(gView.ox + x * s) - gView.ox) / s, Y = (std::round(gView.oy + y * s) - gView.oy) / s;
            img(t, X, Y, X + w, Y + t.h / s, 0, 0, (float)t.w, (float)t.h, tint);
        }
        return w;
    }
    /* no picture: a plain cap with the name */
    const std::string word = toGame(name.compare(0, 6, "Mouse ") ? name : name.substr(6));
    const float sc = h / gFont.lineH * 0.72f, w = std::max(textW(word, sc) + 10, h);
    auto fade = [&](uint32_t c) { return (c & ~IM_COL32_A_MASK) | (tint & IM_COL32_A_MASK); };
    if (draw) {
        cmdRect(x, y, x + w, y + h, fade(IM_COL32(20, 20, 26, 255)));
        cmdRect(x + 1, y + 1, x + w - 1, y + h - 1, fade(IM_COL32(150, 154, 166, 255)));
        cmdRect(x + 1, y + 1, x + w - 1, y + h - 1 - h * 0.12f, fade(IM_COL32(236, 238, 243, 255)));
        text(x + (w - textW(word, sc)) * 0.5f, y + (h * 0.9f - gFont.lineH * sc) * 0.5f, sc, word, fade(IM_COL32(30, 32, 40, 255)), false);
    }
    return w;
}
static float prompt(const char* control, float x, float y, float h, uint32_t tint, bool draw) {
    const bool keys = promptKeys();
    const std::string name = keys ? fe9_input_prompt(control) : fe9_input_prompt_pad(control);
    return name.empty() ? 0 : cap(name, keys, x, y, h, tint, draw);
}

/* the title screen's file menu (fn_801D3D3C, main list shown): a line at the bottom says how to
   open the mod menu, and a click on it opens it (Enzo, 2026-12-20). Picture units (448 high);
   the file menu's 2D space is the frame buffer (608 x 448). */
static std::atomic<int> gTitleTick{0};   /* fe9_title_menu_tick calls; read by the frame */
static int gTitleSeenAt = -100, gFrames;
static const float kHintSc = 0.8f;
/* "Mod Settings [F1]", with a controller "Mod Settings [Select] or hold [Start]". Returns the width;
   draws at (x, y) when draw is set. */
static float titleHintRun(float x, float y, bool draw) {
    const float lh = gFont.lineH * kHintSc, h = lh + 4, x0 = x;
    auto word = [&](const char* t) {
        if (draw) text(x, y, kHintSc, t, kGold);
        x += textW(t, kHintSc);
    };
    word("Mod Settings  ");
    x += prompt("menu", x, y + (lh - h) * 0.5f, h, IM_COL32_WHITE, draw);
    if (!promptKeys()) {
        word("  or hold  ");
        x += prompt("start", x, y + (lh - h) * 0.5f, h, IM_COL32_WHITE, draw);
    }
    return x - x0;
}
static void titleHintRect(float picW, float* x0, float* y0, float* x1, float* y1) {
    float w = titleHintRun(0, 0, false) + 28, h = gFont.lineH * kHintSc + 10;
    *x1 = picW - 14, *x0 = *x1 - w, *y1 = 448.f - 10, *y0 = *y1 - h;
}
static bool titleHintOn();
extern "C" void fe9_title_menu_tick(int shown) {
    if (!shown || !titleHintOn()) return;
    gTitleTick++;
    if (fe9_mods_settings_open() || !gFont.lineH) return;
    float x, y;
    if (fe9_mouse_peek(&x, &y) != 2) return;
    float picW = 448.f * 4.f / 3.f, hx0, hy0, hx1, hy1;
    titleHintRect(picW, &hx0, &hy0, &hx1, &hy1);
    float u = x / 608.f * picW;
    if (u >= hx0 && u < hx1 && y >= hy0 && y < hy1) {
        fe9_mouse_take();
        fprintf(stderr, "fe9-menu: title hint clicked\n");
        gOpenHow = 0;
        fe9_mods_menu_toggle();
    }
}
extern "C" int fe9_app_automated(void);   /* app_mac.cpp */
static bool titleHintOn() {   /* not in scripted runs (their screenshots), unless FE9_TITLE_HINT=1 */
    static int on = getenv("FE9_TITLE_HINT") ? atoi(getenv("FE9_TITLE_HINT")) : !fe9_app_automated();
    return on != 0;
}
/* how far a prompt near the edge moves so that it stands where the curved CRT look shows (x, y) */
static ImVec2 curveShift(float x, float y) {
    const float w = gRec->picW + 2 * gRec->side, tu = (x + gRec->side) / w, tv = y / 448.f;
    float u = tu, v = tv;
    for (int i = 0; i < 4; i++) {
        float pu = u, pv = v;
        aurora_crt_point(&pu, &pv);
        u += tu - pu, v += tv - pv;
    }
    return {(u - tu) * w, (v - tv) * 448.f};
}
static void titleHint(int drawUi) {
    gFrames++;
    if (!titleHintOn()) return;
    if (gTitleTick.exchange(0)) gTitleSeenAt = gFrames;
    if (gFrames - gTitleSeenAt > 2 || fe9_mods_settings_open()) return;
    overlayBegin(drawUi);
    float x0, y0, x1, y1;
    titleHintRect(gView.picW, &x0, &y0, &x1, &y1);
    if (const ImVec2 d = curveShift(x1, y1); drawUi) x0 += d.x, x1 += d.x, y0 += d.y, y1 += d.y;
    cmdRect(x0, y0, x1, y1, IM_COL32(0, 0, 0, 150));
    titleHintRun(x0 + 14, y0 + 5, true);
    static std::string note;   /* a newer version, looked up once a second */
    if (gFrames % 60 == 0) note = toGame(fe9_update_note());
    if (!note.empty()) {
        const float w = textW(note, kHintSc) + 28, h = y1 - y0;
        cmdRect(x1 - w, y0 - 4 - h, x1, y0 - 4, IM_COL32(0, 0, 0, 150));
        text(x1 - w + 14, y0 - 4 - h + 5, kHintSc, note, kWhite);
    }
    overlayEnd(drawUi);
}

/* a fight or a staff (encounter.cpp), bottom right: the speed now with the button that changes it, and
   the pause button; the player's keys while playing by keyboard. It fades in and out, and nothing in
   it moves when the speed changes. Returns the width; draws at (x, y) when draw is set. */
static const float kBarSc = 0.86f;
static float battleBarRun(float x, float y, float alpha, bool draw) {
    const float lh = gFont.lineH * kBarSc, isz = lh + 6, x0 = x;
    const bool paused = fe9_encounter_paused(), keys = hints("game");   /* without: the state alone, while it is not the usual one */
    auto fade = [&](uint32_t c) { return (c & ~IM_COL32_A_MASK) | (uint32_t)((c >> IM_COL32_A_SHIFT) * alpha) << IM_COL32_A_SHIFT; };
    auto word = [&](const std::string& t, uint32_t col, float slot) {
        if (draw) text(x, y, kBarSc, t, fade(col));
        x += std::max(slot, textW(t, kBarSc));
    };
    auto button = [&](const char* control) { if (keys) x += prompt(control, x, y + (lh - isz) * 0.5f, isz, fade(IM_COL32_WHITE), draw) + 5; };
    const float f = fe9_mods_speed();
    if (fe9_setting_float("speed.hold", 3.f) > 1.f && (keys || (f > 1.f && !paused))) {
        char v[16];
        snprintf(v, sizeof v, "%gx", f);
        const bool fast = f > 1.f && !paused;
        const uint32_t on = paused ? kDim : fast ? kGold : kWhite, off = IM_COL32(255, 255, 255, 60);
        button("a");
        word("Speed", on, 0);
        x += 7;
        const float h = lh * 0.52f, w = h * 0.8f, top = y + (lh - h) * 0.5f;
        if (draw)
            for (int i = 0; i < 2; i++)
                cmdTri(x + i * w, top, x + i * w + w, top + h * 0.5f, x + i * w, top + h, fade(i && !fast ? off : on));
        x += 2 * w + 5;
        word(v, on, textW("4x", kBarSc));
        x += 18;
    }
    if (fe9_setting_bool("speed.pause", 1) && (keys || paused)) {
        button("x");
        word(!keys ? "Paused" : paused ? "Resume" : "Pause", paused ? kGold : kWhite, std::max(textW("Resume", kBarSc), textW("Pause", kBarSc)));
        x += 18;
    }
    return std::max(0.f, x - 18 - x0);
}
static void battleBar(int drawUi) {
    static const bool allowed = kBarEnv ? *kBarEnv != '0' : !fe9_app_automated();   /* their screenshots stay */
    static float alpha;
    static uint64_t last;
    const uint64_t now = SDL_GetTicks();
    const float dt = std::min<uint64_t>(now - last, 100) / 1000.f;
    last = now;
    const bool on = allowed && fe9_encounter_on() && !fe9_hud_battle() && fe9_setting_bool("speed.display", 1);
    alpha = std::clamp(alpha + (on ? dt / 0.18f : -dt / 0.25f), 0.f, 1.f);
    if (alpha <= 0.f) return;
    overlayBegin(drawUi);
    if (const float w = battleBarRun(0, 0, alpha, false); w > 0) {
        const float h = gFont.lineH * kBarSc + 12, edge = gView.picW + gRec->side;
        const ImVec2 d = drawUi ? curveShift(edge, 448 - 12) : ImVec2();
        const float x1 = edge + d.x, x0 = x1 - w - 16, y0 = 448 - 12 - h + d.y;
        for (int i = 0; i < 24; i++)   /* the band fades out to the left */
            cmdRect(x0 - 48 + i * 2, y0, x0 - 46 + i * 2, y0 + h, IM_COL32(0, 0, 0, (int)(135 * alpha * i / 24)));
        cmdRect(x0, y0, x1, y0 + h, IM_COL32(0, 0, 0, (int)(135 * alpha)));
        battleBarRun(x0, y0 + 6, alpha, true);
    }
    overlayEnd(drawUi);
}

/* ---- the controls on the map: beside what the game's own corner panel lists (E_CtrlInfo,
   fn_8018DE24) also the camera, the danger zone, rewind, turbo ... With the Keyboard button set this
   takes the place of the game's panel; with a controller's it stands above it. It comes and goes
   with that panel. settings.ini input.hints = all | game | off ---- */
static struct { std::atomic<int> tick{0}; float x, y; uint16_t word[6]; } gPanel;
static bool mapKeysOn() {   /* not in scripted runs (their screenshots), unless FE9_MAP_KEYS=1 */
    static const int allowed = getenv("FE9_MAP_KEYS") ? atoi(getenv("FE9_MAP_KEYS")) : !fe9_app_automated();
    return allowed != 0;
}
/* the game draws its panel (176 x 112) at x, y with these words; 1: it need not, ours has them too */
extern "C" int fe9_ctrlinfo_shown(float x, float y, const uint16_t* words) {
    gPanel.x = x, gPanel.y = y;
    memcpy(gPanel.word, words, sizeof gPanel.word);
    gPanel.tick++;
    return !hints("game") || fe9_hud_map() || (mapKeysOn() && fe9_keyicons_shown());
}
static bool panelOut() {   /* the panel is in the picture; its words stay while it slides out */
    static int seenAt = -100;
    if (gPanel.tick.exchange(0)) seenAt = gFrames;
    return gFrames - seenAt <= 2;
}
/* window/ctrlinfo's pictures 8..22 in words */
static const char* const kWords[15] = {"Conditions", "Next Unit", "Other Unit", "Map Menu", "Map Menu", "Move", "Status", "Range: On",
                                       "Range: Off", "Show Range", "Order", "Back", "End", "Cancel", "Help"};
extern "C" const char* fe9_ctrlinfo_word(int button) {
    if (!panelOut() || gPanel.x > 520 || button < 0 || button > 5) return nullptr;
    const uint16_t w = gPanel.word[button];
    return w >= 8 && w <= 22 ? kWords[w - 8] : nullptr;
}
struct Hint {
    std::vector<std::string> in;   /* inputs, or a controller's buttons */
    const char* label;
    bool on;                       /* a switch that is on now */
};
static void mapKeys(int drawUi) {
    const bool out = panelOut();
    /* the port's own controls while the map cursor is there (not in the menus over the map); what the
       panel said last stays while it slides out */
    const float away = std::clamp((gPanel.x - 412) / (630 - 412), 0.f, 1.f);   /* its places in the game */
    static bool cursor;
    if (away <= 0) cursor = fe9_mouse_map_shown();
    const bool whole = fe9_keyicons_shown(), keys = promptKeys(), extras = cursor && hints("all");
    if (!out || fe9_hud_map() || !mapKeysOn() || !hints("game") || !(whole || extras) || !gFont.lineH) return;
    std::vector<Hint> left, right;
    auto add = [&](std::vector<Hint>& to, const char* label, std::initializer_list<const char*> controls, bool on = false) {
        Hint h{{}, label, on};
        for (const char* c : controls)
            if (std::string n = keys ? fe9_input_prompt(c) : fe9_input_prompt_pad(c); !n.empty()) h.in.push_back(n);
        if (h.in == std::vector<std::string>{"Up", "Left", "Down", "Right"}) h.in = {"Arrows"};
        if (h.in.size() == 2 && h.in[0] == "Mouse Wheel Up" && h.in[1] == "Mouse Wheel Down") h.in = {"Mouse Wheel"};
        if (h.in.empty()) return;
        for (Hint& t : to)   /* two ways to the same thing: one line */
            if (!strcmp(t.label, label)) return (void)t.in.insert(t.in.end(), h.in.begin(), h.in.end());
        to.push_back(std::move(h));
    };
    if (whole) {
        static const char* const kButtons[6] = {"a", "b", "x", "y", "z", "start"};
        for (int i = 0; i < 6; i++)
            if (gPanel.word[i] >= 8 && gPanel.word[i] <= 22) add(left, kWords[gPanel.word[i] - 8], {kButtons[i]});
    }
    if (extras) {
        std::vector<Hint> more;
        if (keys) {
            if (strcmp(fe9_setting_str("input.arrows", "camera"), "cursor") != 0) add(more, "Camera", {"cam_up", "cam_left", "cam_down", "cam_right"});
            add(more, "Turn", {"turn_left", "turn_right"});
            add(more, "Zoom", {"zoom_in", "zoom_out"});
        } else {
            add(more, "Camera", {"c_left"});
            add(more, "Zoom", {"l"});
        }
        add(more, "Danger Zone", {"danger"}, fe9_setting_bool("map.danger_zone", 0));
        if (fe9_rewind_enabled()) add(more, "Rewind", {"rewind"});
        add(more, "Turbo", {"turbo"}, fe9_input_turbo());
        if (fe9_checkpoints_enabled() && fe9_setting_bool("checkpoints.keys", 1)) add(more, "Save, Load", {"checkpoint_save", "checkpoint_load"});
        add(whole ? left : more, "Mod Settings", {"menu"});
        add(whole ? left : more, "Hide Hints", {"hints"});
        for (size_t i = 0; i < more.size(); i++) (whole || i >= (more.size() + 1) / 2 ? right : left).push_back(std::move(more[i]));
    }
    if (left.empty() && right.empty()) return;
    overlayBegin(drawUi);
    const float sc = 0.56f, lh = gFont.lineH * sc, h = 12.5f, rowH = 13.8f, pad = 6, gap = 3, between = 10;
    auto width = [&](const Hint& t) {
        float w = gap + textW(t.label, sc);
        for (const std::string& n : t.in) w += cap(n, keys, 0, 0, h, 0, false, false) + 1;
        return w;
    };
    auto column = [&](const std::vector<Hint>& v, float x, float y) {
        for (const Hint& t : v) {
            float cx = x;
            for (const std::string& n : t.in) cx += cap(n, keys, cx, y + (rowH - h) * 0.5f, h, IM_COL32_WHITE, true, false) + 1;
            text(cx + gap, y + (rowH - lh) * 0.5f, sc, t.label, t.on ? kGold : kWhite);
            y += rowH;
        }
    };
    float w[2] = {};
    for (const Hint& t : left) w[0] = std::max(w[0], width(t));
    for (const Hint& t : right) w[1] = std::max(w[1], width(t));
    const float all = w[0] + w[1] + (w[0] > 0 && w[1] > 0 ? between : 0) + 2 * pad, tall = std::max(left.size(), right.size()) * rowH + 2 * pad - 3;
    /* the game's panel: right edge and, when ours takes its place, bottom */
    float x1 = (412 + 176) / 608.f * gView.picW + gRec->side + away * (all + 40), y1 = whole ? gPanel.y + 112 : gPanel.y - 4;
    if (const ImVec2 d = curveShift(x1, y1); drawUi) x1 += d.x, y1 += d.y;
    const float x0 = x1 - all, y0 = y1 - tall;
    cmdRect(x0, y0, x1, y1, IM_COL32(0, 0, 0, 150));
    column(left, x0 + pad, y0 + pad - 1.5f);
    column(right, x1 - pad - w[1], y0 + pad - 1.5f);
    overlayEnd(drawUi);
}

/* a short message without a window ("Checkpoint saved"), 3 s of real time */
static std::string sNotice;
static uint64_t sNoticeUntil;
extern "C++" void fe9_gamemenu_notice(const std::string& t) {
    sNotice = toGame(t.c_str());
    sNoticeUntil = SDL_GetTicks() + 3000;
}
static void drawNotice(int drawUi) {
    if (SDL_GetTicks() >= sNoticeUntil) return;
    overlayBegin(drawUi);
    const View& v = gView;
    /* the text's own width goes to ellipsize: "w - 36" could round below it and cut a text that fits */
    float sc = 0.95f;
    const float room = v.picW - 52;
    if (float full = textW(sNotice, sc); full > room) sc = std::max(0.7f, sc * room / full * 0.99f);   /* smaller before it is cut */
    const float tw = std::min(textW(sNotice, sc), room), w = tw + 36, h = gFont.lineH * sc + 12, x = (v.picW - w) * 0.5f, y = 22;
    cmdRect(x, y, x + w, y + h, IM_COL32(40, 6, 22, 225));
    cmdRect(x, y, x + w, y + 1, kLine);
    cmdRect(x, y + h - 1, x + w, y + h, kLine);
    text(x + 18, y + 6, sc, ellipsize(sNotice, sc, tw), kWhite);
    overlayEnd(drawUi);
}

/* pictures of list entries (PNG data from the owner of the list), kept once loaded; without one
   the entry stays empty until fe9_gamemenu_picture_changed */
static std::map<std::string, Tex> sCardPictures;
static const Tex* cardPicture(const std::string& key, fe9_picture_load load) {
    auto it = sCardPictures.find(key);
    if (it == sCardPictures.end()) {
        Tex t;
        std::vector<uint8_t> png;
        if (load && load(key, png)) {
            SDL_Surface* s = SDL_LoadPNG_IO(SDL_IOFromConstMem(png.data(), png.size()), true);
            t.img = fromSurface(s);
            if (t.img) t.w = t.img->w, t.h = t.img->h;
        }
        it = sCardPictures.emplace(key, std::move(t)).first;
    }
    return it->second ? &it->second : nullptr;
}
/* a small list in the mod menu's style (the rewind window, mods.cpp): the game's window, title,
   rows with the selection bar and the gauntlet, a grey note row, help line and button hints.
   The controller stays with the caller; for the mouse it asks fe9_gamemenu_window_mouse. */
static struct {
    float picW;
    Rect box, rows, back, ok;   /* rows: the visible entries, each rowH high from entry first on */
    float rowH;
    int first, anim, mouseSel;  /* mouseSel: the entry the mouse selected last, -1 none */
} sWin = {0, {}, {}, {}, {}, 1, 0, 0, -1};
static void pickerWindow(int drawUi, const char* title, const std::vector<Fe9Card>& cards, int sel, const char* note,
                         const char* help, const char* confirm, const std::string& big, fe9_picture_load load) {
    const int n = (int)cards.size();
    static int lastFrame = -100, anim;
    anim = gFrames - lastFrame > 2 ? 0 : anim + 1;   /* fade in again after a pause */
    lastFrame = gFrames;
    if (!gArt.loaded || gArt.sig != texSignature()) loadArt();
    gRec = std::make_shared<Frame>();
    View v = drawUi ? view() : View{0, 0, 1, 448.f * 4.f / 3.f};
    gRec->picW = v.picW;
    float picW = v.picW, picH = 448.f, sc = 1.f, rowH = gFont.lineH * sc + 5, helpSc = 0.85f, noteH = rowH;
    bool tall = false;   /* entries with a second line: a picture beside them, all rows of one height */
    for (const Fe9Card& c : cards) tall = tall || !c.sub.empty();
    const float shotH = 45, shotW = 80, bigH = big.empty() || !cardPicture(big, load) ? 0 : 117, bigW = 208, textX = tall ? shotW + 12 : 0;
    if (tall) rowH = shotH + 5;
    const int kVis = tall ? 5 : 8;
    int vis = std::min(n, kVis), first = std::clamp(sel - kVis / 2, 0, std::max(0, n - kVis));
    if (anim == 0) sWin.mouseSel = -1;
    if (sel == sWin.mouseSel)   /* the list stays under the pointer */
        first = std::clamp(std::clamp(sWin.first, sel - kVis + 1, sel), 0, std::max(0, n - kVis));
    float wU = 400.f;   /* wider when an entry needs it ("Ch.26, Turn 10: Ike defeated Soldier") */
    for (int i = 0; i < n; i++) wU = std::max(wU, std::max(textW(toGame(cards[i].text.c_str()), sc), textW(toGame(cards[i].sub.c_str()), 0.85f)) + textX + 46 + 30);
    wU = std::min(wU, std::min(picW - 60.f, tall ? 600.f : 540.f));
    std::vector<std::string> hl;   /* help: \n starts a new line */
    for (std::string rest = help ? help : ""; !rest.empty();) {
        size_t nl = rest.find('\n');
        for (std::string& l : wrapText(toGame(rest.substr(0, nl).c_str()), helpSc, wU - 64)) hl.push_back(l);
        rest = nl == std::string::npos ? "" : rest.substr(nl + 1);
    }
    if (hl.size() > 3) hl.resize(3);
    static std::string of;   /* the window keeps its size while the selection goes over its entries */
    static size_t helpLines;
    if (const std::string now = std::string(title) + char('0' + n % 64); anim == 0 || now != of) of = now, helpLines = 0;
    helpLines = std::max(helpLines, hl.size());
    float hU = 18 + gFont.lineH * 1.15f + 12 + (bigH ? bigH + 8 : 0) + vis * rowH + (n > vis ? 8 : 0) + (note ? noteH : 0) + 10 + helpLines * gFont.lineH * helpSc + 8 + 20 + 22;
    float x0 = (picW - wU) * 0.5f, x1 = x0 + wU, y0 = (picH - hU) * 0.5f, y1 = y0 + hU;
    float fade = std::min(1.f, (anim + 1) / 8.f), slide = (1.f - fade) * 10;
    cmdDim(picW, picH, 110 * fade);
    y0 += slide, y1 += slide;
    frame(x0, y0, x1, y1);
    float titleY = y0 + 18, rowTop = titleY + gFont.lineH * 1.15f + 12, labelX = x0 + 46;
    std::string t = toGame(title);
    text((x0 + x1) * 0.5f - textW(t, 1.1f) * 0.5f, titleY, 1.1f, t, kGold);
    cmdLine(x0 + 26, rowTop - 6, x1 - 26, rowTop - 6, kLine, 0.8f);
    auto shot = [&](const std::string& key, float px0, float py0, float w, float h) {
        const Tex* t = key.empty() ? nullptr : cardPicture(key, load);
        cmdRect(px0 - 1, py0 - 1, px0 + w + 1, py0 + h + 1, kLine);
        cmdRect(px0, py0, px0 + w, py0 + h, IM_COL32(12, 8, 14, 255));
        if (!t) return;
        float k = std::min(w / t->w, h / t->h), tw = t->w * k, th = t->h * k;
        cmdImage(*t, px0 + (w - tw) * 0.5f, py0 + (h - th) * 0.5f, px0 + (w + tw) * 0.5f, py0 + (h + th) * 0.5f, 0, 0, (float)t->w, (float)t->h);
    };
    if (bigH) {
        shot(big, (x0 + x1 - bigW) * 0.5f, rowTop + 1, bigW, bigH);
        rowTop += bigH + 8;
    }
    float y = rowTop;
    sWin.picW = picW, sWin.anim = anim, sWin.first = first, sWin.rowH = rowH;
    sWin.box = {x0, y0, x1, y1}, sWin.rows = {x0, rowTop, x1, rowTop + vis * rowH};
    for (int i = first; i < first + vis; i++, y += rowH) {
        bool on = i == sel;
        if (on) bar(x0 + 22, y, x1 - 12, y + rowH, kBar);
        const Fe9Card& c = cards[i];
        float tx = labelX + (c.sub.empty() ? 0 : textX), lh = gFont.lineH * sc, block = c.sub.empty() ? lh : lh + gFont.lineH * 0.85f + 2;
        float ty = y + (rowH - block) * 0.5f;
        if (!c.sub.empty()) {
            shot(c.picture, labelX, y + (rowH - shotH) * 0.5f, shotW, shotH);
            text(tx, ty + lh + 2, 0.85f, ellipsize(toGame(c.sub.c_str()), 0.85f, x1 - 28 - tx), kGrey);
        }
        text(tx, ty, sc, ellipsize(toGame(c.text.c_str()), sc, x1 - 28 - tx), on ? kWhite : kDim);
        if (on && gArt.hand) {
            float hs = 40, bob = std::sin(anim * 0.16f) * 2.5f, hx = x0 - 14 + bob, hy = y + rowH * 0.5f - hs * 0.45f;
            img(gArt.hand, hx, hy, hx + hs, hy + hs, 0, 0, 40, 40);
        }
    }
    if (first > 0) cmdTri((x0 + x1) * 0.5f, rowTop - 6, (x0 + x1) * 0.5f - 6, rowTop, (x0 + x1) * 0.5f + 6, rowTop, kGold);
    if (first + vis < n) {   /* below the last row, in its own gap (not over the text) */
        float cx = (x0 + x1) * 0.5f, by = rowTop + vis * rowH + 2;
        cmdTri(cx, by + 6, cx - 6, by, cx + 6, by, kGold);
        y += 8;
    }
    if (note) {
        text(labelX, y + (noteH - gFont.lineH * 0.9f) * 0.5f, 0.9f, ellipsize(toGame(note), 0.9f, x1 - 28 - labelX), kGrey);
        y += noteH;
    }
    float helpY = y + 10;
    cmdLine(x0 + 26, helpY - 5, x1 - 26, helpY - 5, kLine, 0.8f);
    for (size_t k = 0; k < hl.size(); k++) text(x0 + 32, helpY + k * gFont.lineH * helpSc, helpSc, hl[k], kDim);
    hintRow({{IC_STICK_V, "Select"}, {IC_B, "Back"}, {IC_A, confirm ? confirm : "Confirm"}}, (x0 + x1) * 0.5f, y1 - 22 - 20, sWin.back, sWin.ok);
    if (drawUi) emitImGui(*gRec);
    gLast = gRec;   /* screenshots */
    gRec = nullptr;
}
void fe9_gamemenu_picker(int drawUi, const char* title, const char* const* items, int n, int sel, const char* note,
                         const char* help, const char* confirm) {
    std::vector<Fe9Card> cards(n);
    for (int i = 0; i < n; i++) cards[i].text = items[i];
    pickerWindow(drawUi, title, cards, sel, note, help, confirm, "", nullptr);
}
extern "C++" void fe9_gamemenu_cards(int drawUi, const char* title, const std::vector<Fe9Card>& cards, int sel, const char* note,
                                     const char* help, const char* confirm, const std::string& big, fe9_picture_load load) {
    pickerWindow(drawUi, title, cards, sel, note, help, confirm, big, load);
}
/* right after the window was drawn: the pointer over an entry and the wheel move *sel, a click on an
   entry or on a prompt chooses, the right button and a click beside the window go back, as in the
   menu. 1 confirm, 2 back */
int fe9_gamemenu_window_mouse(int n, int* sel) {
    float mu, mv, cu, cv;
    int moved, click, rclick, wheel, was = *sel;
    fe9_mouse_take_menu(&mu, &mv, &moved, &click, &cu, &cv, &rclick, &wheel);
    if (sWin.anim == 0) return 0;   /* what opened the window, a resting pointer */
    auto rowAt = [&](float x, float y) { return sWin.rows.has(x, y) ? std::min(n - 1, sWin.first + (int)((y - sWin.rows.y0) / sWin.rowH)) : -1; };
    const float cx = cu * sWin.picW, cy = cv * 448.f;
    if (int r = moved ? rowAt(mu * sWin.picW, mv * 448.f) : -1; r >= 0) *sel = sWin.mouseSel = r;
    if (wheel) *sel = sWin.mouseSel = std::clamp(*sel - wheel, 0, std::max(0, n - 1));
    int r = click ? rowAt(cx, cy) : -1, got = 0;
    if (r >= 0) *sel = sWin.mouseSel = r, got = 1;
    else if (click && sWin.ok.has(cx, cy)) got = 1;
    else if (rclick || (click && (sWin.back.has(cx, cy) || !sWin.box.has(cx, cy)))) got = 2;
    if (click && traceMenu()) fprintf(stderr, "fe9-menu: window click at %.0f,%.0f entry %d: %d\n", cx, cy, r, got);
    if (*sel != was && !got) sound("SFX_SYS_CURSOR_WINDOW_MOVE2");
    return got;
}
extern "C++" void fe9_gamemenu_picture_changed(const std::string& key) { sCardPictures.erase(key); }
/* at most w x h: every pixel is the mean of the pixels it covers */
extern "C++" std::vector<uint8_t> fe9_small_png(const uint8_t* rgba, unsigned sw, unsigned sh, unsigned w, unsigned h) {
    std::vector<uint8_t> out;
    if (!sw || !sh) return out;
    float k = std::min(1.f, std::min((float)w / sw, (float)h / sh));
    w = std::max(1u, (unsigned)(sw * k + 0.5f)), h = std::max(1u, (unsigned)(sh * k + 0.5f));
    std::vector<uint8_t> px((size_t)w * h * 3);
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++) {
            unsigned x0 = x * sw / w, x1 = std::max(x0 + 1, (x + 1) * sw / w), y0 = y * sh / h, y1 = std::max(y0 + 1, (y + 1) * sh / h);
            uint64_t sum[3] = {};
            for (unsigned yy = y0; yy < y1; yy++)
                for (unsigned xx = x0; xx < x1; xx++)
                    for (int c = 0; c < 3; c++) sum[c] += rgba[((size_t)yy * sw + xx) * 4 + c];
            for (int c = 0; c < 3; c++) px[((size_t)y * w + x) * 3 + c] = (uint8_t)(sum[c] / ((uint64_t)(x1 - x0) * (y1 - y0)));
        }
    SDL_Surface* s = SDL_CreateSurfaceFrom((int)w, (int)h, SDL_PIXELFORMAT_RGB24, px.data(), (int)w * 3);
    SDL_IOStream* io = SDL_IOFromDynamicMem();
    if (s && io && SDL_SavePNG_IO(s, io, false)) {
        Sint64 n = SDL_TellIO(io);
        void* p = SDL_GetPointerProperty(SDL_GetIOProperties(io), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr);
        if (p && n > 0) out.assign((uint8_t*)p, (uint8_t*)p + n);
    }
    if (io) SDL_CloseIO(io);
    if (s) SDL_DestroySurface(s);
    return out;
}

void fe9_gamemenu_frame(int drawUi) {
    bool open = fe9_mods_settings_open() != 0;
    static bool sInit;
    if (!sInit) {
        sInit = true;
        if (strcmp(fe9_setting_str("menu.style", "game"), "classic") == 0) gClassic = true;
    }
    if (open && !gWasOpen) {   /* opened */
        gStack.clear();
        gPage = P_MAIN;
        gAnim = 0;
        envPage();
        sound("SFX_SYS_WINDOW_OPEN1");
        fprintf(stderr, "fe9-menu: open%s%s\n", gOpenHow == 1 ? " (map menu)" : "", gClassic ? " (Advanced View)" : "");
        gOpenHow = 0;
        if (traceMenu())   /* every page's rows */
            for (int i = 0; i < kNumPages; i++) {
                GRows rows;
                kPages[i].build(rows);
                for (const GRow& r : rows)
                    fprintf(stderr, "fe9-menu: [%s] %s%s\n", kPages[i].title, r.label.c_str(),
                            r.kind == GRow::Toggle || r.kind == GRow::Choice
                                ? (" = " + (r.cur >= 0 && r.cur < (int)r.names.size() ? r.names[r.cur] : std::string("?"))).c_str()
                                : "");
            }
    } else if (!open && gWasOpen) {
        sound("SFX_SYS_WINDOW_CLOSE1");
        fprintf(stderr, "fe9-menu: closed\n");
        gClassic = strcmp(fe9_setting_str("menu.style", "game"), "classic") == 0;
        gLast = nullptr;
    }
    gWasOpen = open;
    if (!open || gClassic) {
        gLast = nullptr;
        if (!open) {
            if (drawUi && !gArt.loaded) loadArt();   /* the mouse pointer is in it too */
            keyArt();
            titleHint(drawUi), fe9_hud_frame(drawUi), mapKeys(drawUi), battleBar(drawUi), drawNotice(drawUi);
        }
        return;
    }
    keyArt();
    if (!gArt.loaded || gArt.sig != texSignature()) loadArt();
    gRec = std::make_shared<Frame>();
    int page = gPage;
    drawAndHandle(drawUi != 0);
    /* a page change (open / back) leaves the frame empty: draw the new page in the same frame,
       or the whole menu vanishes for one frame (the flicker on every page change) */
    if (gPage != page && fe9_mods_settings_open() && !gClassic && gRec->cmds.empty()) drawAndHandle(drawUi != 0, false);
    if (traceMenu() && fe9_mods_settings_open() && !gClassic && gRec->cmds.empty())
        fprintf(stderr, "fe9-menu: frame %d drew nothing (flicker)\n", gAnim);
    if (fe9_mods_settings_open() && !gClassic && !gRec->cmds.empty()) {
        if (drawUi) emitImGui(*gRec);
        gLast = gRec;
    } else {
        gLast = nullptr;
    }
    gRec = nullptr;
    if (traceMenu()) {
        static int lastPage = -1, lastSel = -1;
        if (gPage != lastPage || gSel[gPage] != lastSel) {
            fprintf(stderr, "fe9-menu: page %s row %d\n", kPages[gPage].title, gSel[gPage]);
            lastPage = gPage, lastSel = gSel[gPage];
        }
    }
    gAnim++;
}

} // extern "C"

/* ---- fe9/ui.h: the same for hud.cpp and unitmenu.cpp ---- */
namespace fe9ui {
void begin(int drawUi) { overlayBegin(drawUi); }
void end(int drawUi) { overlayEnd(drawUi); }
float width() { return gRec ? gRec->picW : kH * 4 / 3; }
float side() { return gRec ? gRec->side : 0; }
float lineH(float sc) { return gFont.lineH * sc; }
float textW(const std::string& s, float sc) { return ::textW(toGame(s), sc); }
void text(float x, float y, float sc, const std::string& s, uint32_t col) { ::text(x, y, sc, toGame(s), col); }
void rect(float x0, float y0, float x1, float y1, uint32_t col) { cmdRect(x0, y0, x1, y1, col); }
void line(float x0, float y0, float x1, float y1, float thick, uint32_t col) { cmdLine(x0, y0, x1, y1, col, thick); }
void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t col) { cmdTri(x0, y0, x1, y1, x2, y2, col); }
void bar(float x0, float y0, float x1, float y1, uint32_t col) { ::bar(x0, y0, x1, y1, col); }
void sound(const char* name) { ::sound(name); }
float key(const char* control, float x, float y, float h, uint32_t tint, bool draw) {
    const std::string name = fe9_input_prompt(control);
    return name.empty() ? 0 : cap(name, true, x, y, h, tint, draw, false);
}
void hand(float x, float y, float size) {
    if (gArt.hand) img(gArt.hand, x - size, y - size * 0.45f, x, y + size * 0.55f, 0, 0, 40, 40);
}
/* fn_8008C1D8 style 1, any width: the corners keep their size, the straight gold line between them stretches */
void window(float x0, float y0, float x1, float y1, float sc) {
    if (!gArt.winTop || !gArt.winFill) {
        cmdRect(x0, y0, x1, y1, IM_COL32(10, 12, 60, 200));
        return;
    }
    const float h = 16 * sc, end = std::min(24 * sc, (x1 - x0) / 2);
    img(gArt.winFill, x0 + 4 * sc, y0 + 8 * sc, x1 - 4 * sc, y1 - 8 * sc, 0, 0, 112, 8, IM_COL32(255, 255, 255, 0xD1));
    img(gArt.winSide, x0 + sc, y0 + h, x0 + 9 * sc, y1 - h, 0, 0, 8, 8);
    img(gArt.winSide, x1 - 9 * sc, y0 + h, x1 - sc, y1 - h, 8, 0, 0, 8);
    auto edge = [&](const Tex& t, float y) {
        img(t, x0, y, x0 + end, y + h, 0, 0, 24, 16);
        img(t, x0 + end, y, x1 - end, y + h, 24, 0, 96, 16);
        img(t, x1 - end, y, x1, y + h, 96, 0, 120, 16);
    };
    edge(gArt.winTop, y0);
    edge(gArt.winBottom, y1 - h);
}
/* xinfo.tpl 31 (160 x 32): its ends 20 wide */
void plate(float x0, float y0, float x1, float y1, uint32_t tint) {
    if (!gArt.plate) {
        cmdRect(x0, y0, x1, y1, IM_COL32(50, 22, 8, 230));
        return;
    }
    const float e = std::min(20 * (y1 - y0) / 27, (x1 - x0) / 2);   /* rows 0..26 hold the picture */
    img(gArt.plate, x0, y0, x0 + e, y1, 0, 0, 20, 27, tint);
    img(gArt.plate, x0 + e, y0, x1 - e, y1, 20, 0, 140, 27, tint);
    img(gArt.plate, x1 - e, y0, x1, y1, 140, 0, 160, 27, tint);
}
}  // namespace fe9ui
