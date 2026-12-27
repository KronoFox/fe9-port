/* keyicons.cpp: the button-icons mod's Keyboard set (F1 -> Textures -> Button icons).
 *
 * The mod brings a kit (tools/mods/button_icons: draw_keys.py, build_button_icons.py):
 *   Keyboard/keys/ + keys.tsv   a picture of every key and mouse button, by the name input.cpp uses
 *   Keyboard/sheet.png          the game's icon sheet at 4x without its button glyphs
 *   Keyboard/cells.tsv          the sheet's texture key, and which button goes into which cell
 * This file puts the pictures of the inputs that are bound now into the sheet and hands it to
 * Aurora as the texture's replacement: every help text of the game then names the player's own keys.
 * Mouse buttons are shown for confirm / back / select while the mouse is in use, keys otherwise.
 * The map corner panel is drawn by gamemenu.cpp instead, with the same pictures. */
#include "fe9/gamemenu.h"
#include "fe9/keyicons.h"
#include "fe9/mods.h"

#include <dolphin/gx.h>
#include <aurora/texture.hpp>
#include <SDL3/SDL_surface.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <vector>

namespace fs = std::filesystem;

namespace {
using Img = Fe9Img;
using ImgPtr = std::shared_ptr<const Img>;
constexpr uint32_t kRgba8 = 0x46;   /* GX_TF_RGBA8_PC */

ImgPtr png(const fs::path& p) {
    SDL_Surface* s = SDL_LoadPNG(p.string().c_str());
    if (!s) return nullptr;
    SDL_Surface* c = SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(s);
    if (!c) return nullptr;
    auto im = std::make_shared<Img>();
    im->w = c->w, im->h = c->h, im->px.resize((size_t)c->w * c->h * 4);
    for (int y = 0; y < c->h; y++) memcpy(&im->px[(size_t)y * c->w * 4], (uint8_t*)c->pixels + y * c->pitch, (size_t)c->w * 4);
    SDL_DestroySurface(c);
    return im;
}

/* w x h: every pixel is the mean of the area it covers */
Img scaled(const Img& in, int w, int h) {
    struct Span { int from; std::vector<float> f; };
    auto spans = [](int n, int m) {
        std::vector<Span> v(m);
        for (int i = 0; i < m; i++) {
            float a = (float)i * n / m, b = (float)(i + 1) * n / m;
            if (b - a < 1) { const float c = (a + b) / 2; a = std::max(0.f, c - 0.5f), b = std::min((float)n, c + 0.5f); }
            v[i].from = (int)a;
            for (int k = (int)a; k < n && k < b; k++) v[i].f.push_back(std::min(b, k + 1.f) - std::max(a, (float)k));
        }
        return v;
    };
    Img out;
    out.w = w, out.h = h, out.px.resize((size_t)w * h * 4);
    const std::vector<Span> sx = spans(in.w, w), sy = spans(in.h, h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float s[4] = {}, all = 0;
            for (size_t j = 0; j < sy[y].f.size(); j++)
                for (size_t i = 0; i < sx[x].f.size(); i++) {
                    const uint8_t* p = &in.px[((size_t)(sy[y].from + j) * in.w + sx[x].from + i) * 4];
                    const float f = sy[y].f[j] * sx[x].f[i], a = f * p[3];
                    s[0] += p[0] * a, s[1] += p[1] * a, s[2] += p[2] * a, s[3] += a, all += f;
                }
            uint8_t* d = &out.px[((size_t)y * w + x) * 4];
            for (int k = 0; k < 3; k++) d[k] = s[3] > 0 ? (uint8_t)(s[k] / s[3] + 0.5f) : 0;
            d[3] = all > 0 ? (uint8_t)(s[3] / all + 0.5f) : 0;
        }
    return out;
}

/* ---- the kit ---- */
struct Cell { int x, y, w, h; std::string role; };
struct Kit {
    fs::path mod;                                                   /* the mod's folder, empty: not built */
    std::map<std::string, std::pair<std::string, std::string>> keys;   /* input -> its picture, its wide picture */
    std::map<std::string, ImgPtr> pictures;                         /* by file */
    std::vector<Cell> cells;
    std::string key;
    ImgPtr sheet;
};
Kit gKit;

std::vector<std::string> split(const std::string& l) {
    std::vector<std::string> v(1);
    for (char c : l)
        if (c == '\t') v.emplace_back();
        else if (c != '\r') v.back() += c;
    return v;
}
void loadKit() {
    static bool tried;
    if (tried) return;
    tried = true;
    const std::string mod = fe9_mods_base_dir("button-icons");
    if (mod.empty()) return;
    gKit.mod = mod;
    const fs::path dir = gKit.mod / "Keyboard";
    std::ifstream keys(dir / "keys" / "keys.tsv"), cells(dir / "cells.tsv");
    for (std::string l; std::getline(keys, l);)
        if (auto v = split(l); v.size() >= 2 && l.compare(0, 2, "# ") != 0) gKit.keys[v[0]] = {v[1], v.size() > 2 ? v[2] : ""};
    for (std::string l; std::getline(cells, l);) {
        auto v = split(l);
        if (l.empty() || l[0] == '#') continue;
        if (v.size() == 1) gKit.key = v[0];
        else if (v.size() == 5) gKit.cells.push_back({atoi(v[0].c_str()), atoi(v[1].c_str()), atoi(v[2].c_str()), atoi(v[3].c_str()), v[4]});
    }
}
ImgPtr picture(const fs::path& file) {
    auto [it, fresh] = gKit.pictures.try_emplace(file.string());
    if (fresh) it->second = png(file);
    return it->second;
}
ImgPtr keyPicture(const std::string& input, bool wide) {
    loadKit();
    auto it = gKit.keys.find(input);
    if (it == gKit.keys.end()) return nullptr;
    const auto& [file, big] = it->second;
    return picture(gKit.mod / "Keyboard" / "keys" / (wide && !big.empty() ? big : file));
}

/* ---- the icon sheet ---- */
/* what stands in a cell: inputs, and how they are arranged */
struct Content {
    enum { One, Column, Row, Cross } how = One;
    std::vector<std::string> in;
};
std::string direction(const char* way) {   /* up, down, left, right, as the menus take them */
    for (const char* group : {"dpad_", "stick_", "cam_"})
        if (std::string s = fe9_input_prompt((std::string(group) + way).c_str()); !s.empty()) return s;
    return "";
}
Content content(const std::string& role) {
    auto one = [](const char* control, const char* other = nullptr) {
        std::string s = fe9_input_prompt(control);
        if (s.empty() && other) s = fe9_input_prompt(other);
        return Content{Content::One, {s}};
    };
    if (role == "south") return one("a");
    if (role == "east") return one("b");
    if (role == "west") return one("x");
    if (role == "north") return one("y");
    if (role == "rb") return one("z");
    if (role == "start") return one("start");
    if (role == "lt") return one("turn_left", "l");
    if (role == "rt") return one("turn_right", "r");
    if (role == "rs") return {Content::Row, {fe9_input_prompt("turn_left"), fe9_input_prompt("turn_right")}};
    if (role == "ls_v") {
        if (fe9_input_by_mouse()) return {Content::One, {"Mouse Wheel"}};
        return {Content::Column, {direction("up"), direction("down")}};
    }
    if (role == "ls_h") return {Content::Row, {direction("left"), direction("right")}};
    return {Content::Cross, {direction("up"), direction("left"), direction("down"), direction("right")}};
}
/* arrow keys that stand together have a picture of their own */
Content joined(Content c) {
    using V = std::vector<std::string>;
    if (c.in == V{"Up", "Down"}) return {Content::One, {"Up+Down"}};
    if (c.in == V{"Left", "Right"}) return {Content::One, {"Left+Right"}};
    if (c.in == V{"Up", "Left", "Down", "Right"}) return {Content::One, {"Arrows"}};
    return c;
}
void paste(Img& to, const Img& im, int x0, int y0) {
    for (int y = 0; y < im.h; y++)
        for (int x = 0; x < im.w; x++) {
            const uint8_t* s = &im.px[((size_t)y * im.w + x) * 4];
            const int X = x0 + x, Y = y0 + y;
            if (s[3] && X >= 0 && Y >= 0 && X < to.w && Y < to.h) memcpy(&to.px[((size_t)Y * to.w + X) * 4], s, 4);
        }
}
/* the picture of `input` as large as it fits into w x h, centred there */
void put(Img& to, const std::string& input, float x, float y, float w, float h) {
    ImgPtr p = keyPicture(input, w > h * 1.4f);
    if (!p) return;
    const float k = std::min(w / p->w, h / p->h);
    const int pw = std::max(1, (int)(p->w * k + 0.5f)), ph = std::max(1, (int)(p->h * k + 0.5f));
    paste(to, scaled(*p, pw, ph), (int)(x + (w - pw) / 2 + 0.5f), (int)(y + (h - ph) / 2 + 0.5f));
}
std::shared_ptr<Img> compose(const std::vector<Content>& all) {
    if (!gKit.sheet) gKit.sheet = png(gKit.mod / "Keyboard" / "sheet.png");
    if (!gKit.sheet) return nullptr;
    auto im = std::make_shared<Img>(*gKit.sheet);
    for (size_t i = 0; i < all.size(); i++) {
        const Cell& c = gKit.cells[i];
        const std::vector<std::string>& in = all[i].in;
        const float m = c.h * 0.03f, x = c.x + m, y = c.y + m, w = c.w - 2 * m, h = c.h - 2 * m, s = w / 3;
        switch (all[i].how) {
        case Content::One: put(*im, in[0], x, y, w, h); break;
        case Content::Column: put(*im, in[0], x, y, w, h / 2 - 1), put(*im, in[1], x, y + h / 2 + 1, w, h / 2 - 1); break;
        case Content::Row: put(*im, in[0], x, y, w / 2 - 1, h), put(*im, in[1], x + w / 2 + 1, y, w / 2 - 1, h); break;
        case Content::Cross:
            put(*im, in[0], x + s, y + h / 2 - s, s, s);
            for (int k = 1; k < 4; k++) put(*im, in[k], x + (k - 1) * s, y + h / 2, s, s);
            break;
        }
    }
    return im;
}

struct Made { std::string sig; ImgPtr im; };
std::vector<Made> gMade;   /* the last few: mouse and keys take turns */
ImgPtr gShown;
aurora::texture::ReplacementRegistration gReg{};
}  // namespace

bool fe9_keyicons_shown(void) { return gShown != nullptr; }
std::shared_ptr<const Fe9Img> fe9_keyicons_sheet(void) { return gShown; }

void fe9_keyicons_frame(void) {
    static int frame;
    static bool wasOn, wasMouse;
    static std::string sig;
    const std::string dir = fe9_mods_variant_dir("button-icons");
    const bool on = !dir.empty() && fs::path(dir).filename() == "Keyboard", mouse = fe9_input_by_mouse();
    if (on == wasOn && mouse == wasMouse && ++frame % 10) return;   /* a new binding: six times a second */
    wasOn = on, wasMouse = mouse;
    if (!on) {
        if (gShown) aurora::texture::unregister_replacement(gReg), gReg = {}, gShown = nullptr, sig.clear();
        return;
    }
    loadKit();
    std::vector<Content> all;
    std::string now;
    for (const Cell& c : gKit.cells) {
        all.push_back(joined(content(c.role)));
        for (const std::string& s : all.back().in) now += s + "\t";
    }
    if (now == sig || all.empty()) return;
    sig = now;
    auto it = std::find_if(gMade.begin(), gMade.end(), [&](const Made& m) { return m.sig == now; });
    if (it == gMade.end()) {
        ImgPtr im = compose(all);
        if (!im) return;
        if (gMade.size() >= 4) gMade.erase(gMade.begin() + (gMade[0].im == gShown));
        gMade.push_back({now, im});
        it = gMade.end() - 1;
    }
    auto key = aurora::texture::parse_replacement_filename(gKit.key + ".png");
    if (!key) return;
    const ImgPtr im = it->im;
    const auto reg = aurora::texture::register_replacement(
        *key, {.bytes = im->px, .width = (uint32_t)im->w, .height = (uint32_t)im->h, .mipCount = 1, .gxFormat = kRgba8, .label = "fe9 keys"},
        {.priority = 10});
    if (gShown) aurora::texture::unregister_replacement(gReg);
    gReg = reg, gShown = im;
    if (getenv("FE9_TRACE_MENU")) {
        std::replace(now.begin(), now.end(), '\t', '|');
        fprintf(stderr, "fe9-keys: %s\n", now.c_str());
    }
}

std::shared_ptr<const Fe9Img> fe9_key_picture(const std::string& input, int px, bool wide) {
    ImgPtr p = keyPicture(input, wide);
    return p ? std::make_shared<Img>(scaled(*p, std::max(1, (p->w * px + p->h / 2) / p->h), px)) : nullptr;
}
std::shared_ptr<const Fe9Img> fe9_pad_picture(const std::string& role, int px) {
    loadKit();
    if (gKit.mod.empty() || role.empty()) return nullptr;
    std::string style = fs::path(fe9_mods_variant_dir("button-icons")).filename().string();
    if (style.empty() || style == "Keyboard") style = fe9_input_pad_style();
    if (style.empty()) style = "Xbox";
    ImgPtr p = picture(gKit.mod / style / "textures" / "icons" / ("fe9menu_" + role + ".png"));
    return p ? std::make_shared<Img>(scaled(*p, std::max(1, (p->w * px + p->h / 2) / p->h), px)) : nullptr;
}
