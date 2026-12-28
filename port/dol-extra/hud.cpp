/* hud.cpp: buttons on the screen for the mouse, plaques from the game's own window art, so that everything
   the map, a fight and a scene take from other buttons can be clicked (docs/port/P7_APP.md "Mouse").

     input.buttons = on | off       on    off: the list of keys in the corner (gamemenu.cpp mapKeys)
     input.hints   = all | game     all   game: without the port's own row (camera, save, turbo ...)

   Only while keyboard and mouse are used; a controller has the list with its buttons. The hints key hides
   them too. A button does what its key does: it taps the pad's button (fe9_input_tap) or calls what the key
   calls. The places go to mouse.cpp (fe9_mouse_zones): a click there is no click on the map.
   FE9_HUD=1: also in scripted runs (their pictures stay as they were otherwise).
   All on the game thread, once per frame (gamemenu.cpp fe9_gamemenu_frame). */
#include "fe9/encounter.h"
#include "fe9/gamemenu.h"
#include "fe9/host.h"
#include "fe9/mods.h"
#include "fe9/mouse.h"
#include "fe9/ui.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

extern "C" {
int fe9_app_automated(void);
void* fn_800AA794(void);           /* the unit under the map cursor */
int fn_80010B78(const void* text, int font, float scale);   /* the width of a text */
void* fn_8000C0C0(void* script);   /* first proc running this script */
extern uint8_t lbl_8028FE50[];     /* E_Talk */
}

namespace {
using namespace fe9ui;
constexpr int kA = 0x100, kB = 0x200, kX = 0x400, kY = 0x800, kZ = 0x10, kStart = 0x1000;
constexpr float kPlate = 20, kGap = 3, kEdge = 9, kText = 0.62f, kCap = 12.5f;

enum Id {
    kNext = 1, kStatus, kConditions, kMap, kEnd, kBack, kDanger, kRewind, kSave, kLoad, kTurbo, kMods, kTurnL, kTurnR, kZoomIn, kZoomOut,
    kSpeed, kPause, kSkip, kPanelFirst,
};
struct Button {
    int id;
    std::string label;
    const char* control;   /* its key is shown */
    bool on = false, enabled = true;
};

int gFrameNo, gMapAt = -100, gBattleAt = -100;
int gOver, gClicked, gHeld;
std::vector<float> gRects;
std::vector<int> gIds;

int64_t ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
bool allowed() {
    static const char* const env = getenv("FE9_HUD");
    static const bool on = env ? *env != '0' : !fe9_app_automated();
    return on;
}
bool hintsAt(bool all) {
    const char* v = fe9_setting_str("input.hints", "all");
    return strcmp(v, "off") != 0 && (!all || strcmp(v, "game") != 0);
}
bool mouse() { return allowed() && fe9_input_by_key() && fe9_mouse_enabled(); }
bool buttons() { return mouse() && hintsAt(false) && fe9_setting_bool("input.buttons", 1); }

float inner(const Button& b, float x, float y, bool draw) {
    const float x0 = x;
    if (const float w = key(b.control, x, y + (kPlate - kCap) * 0.5f - 0.5f, kCap, b.enabled ? rgba(255, 255, 255) : rgba(255, 255, 255, 110), draw); w > 0) x += w + 3;
    if (draw) text(x, y + (kPlate - lineH(kText)) * 0.5f, kText, b.label, !b.enabled ? kGrey : b.on ? kGold : kWhite);
    return x + textW(b.label, kText) - x0;
}
/* one plaque; true: clicked */
bool plaque(const Button& b, float x, float y, float w) {
    const bool click = fe9_hud_zone(b.id, x, y, x + w, y + kPlate), over = gOver == b.id && b.enabled, down = over && gHeld == b.id;
    plate(x, y, x + w, y + kPlate, down ? rgba(170, 170, 170) : over ? rgba(255, 255, 255) : b.enabled ? rgba(214, 214, 214) : rgba(140, 140, 140));
    if (over || b.on) bar(x + 8, y + 2, x + w - 8, y + kPlate - 3, over ? rgba(255, 236, 170, 130) : rgba(255, 210, 110, 80));
    if (!b.label.empty()) inner(b, x + (w - inner(b, 0, 0, false)) * 0.5f, y + (down ? 0.7f : 0), true);
    if (click && !b.enabled) sound("SFX_SYS_ERROR1");
    return click && b.enabled;
}
/* a row that ends at x1; the id clicked, or 0 */
int row(const std::vector<Button>& v, float x1, float y, float* x0 = nullptr) {
    int hit = 0;
    float x = x1;
    for (size_t i = v.size(); i-- > 0;) {
        const float w = std::max(46.f, inner(v[i], 0, 0, false) + 18);
        x -= w;
        if (plaque(v[i], x, y, w)) hit = v[i].id;
        x -= kGap;
    }
    if (x0) *x0 = x;
    return hit;
}

/* the camera's four: they work as long as they are held */
void camera(float x1, float y) {
    float turn = 0, zoom = 0;
    static const int ids[4] = {kTurnL, kTurnR, kZoomOut, kZoomIn};
    float x = x1 - 4 * (kPlate + 2);
    for (int i = 0; i < 4; i++, x += kPlate + 2) {
        plaque({ids[i], "", ""}, x, y, kPlate);
        const float cx = x + kPlate * 0.5f, cy = y + kPlate * 0.5f - 0.5f;
        if (i >= 2) {
            rect(cx - 4, cy - 0.8f, cx + 4, cy + 0.8f, kWhite);
            if (i == 3) rect(cx - 0.8f, cy - 4, cx + 0.8f, cy + 4, kWhite);
        } else {   /* most of a circle with an arrow head */
            const float s = i ? 1.f : -1.f, r = 4.2f;
            float px = 0, py = 0;
            for (int k = 0; k <= 12; k++) {
                const float a = (-215 + 250.f * k / 12) * 0.0174533f, qx = cx + s * r * std::cos(a), qy = cy + r * std::sin(a) + 0.6f;
                if (k) line(px, py, qx, qy, 1.5f, kWhite);
                px = qx, py = qy;
            }
            tri(px - 3.4f, py - 1.2f, px + 2.6f, py - 1.2f, px - 0.4f * s, py + 3.2f, kWhite);
        }
        if (gHeld == ids[i] && gOver == ids[i]) i == 0 ? turn = -1 : i == 1 ? turn = 1 : i == 2 ? zoom = 1 : zoom = -1;
    }
    fe9_input_camera(turn, zoom);
}

void map() {
    const bool free = fe9_mouse_map_free(), moving = fe9_unitmenu_moving(), shown = fe9_mouse_map_shown();
    static int64_t sure;
    if (!free || moving) sure = 0;
    if (!shown) {   /* a menu over the map */
        if (!fe9_mouse_map_seen()) return;
        /* what the game's corner panel says; A is the click itself */
        static const struct { int word; const char* control; int bits; } kPanel[] = {{5, "start", kStart}, {4, "z", kZ}, {2, "x", kX}, {3, "y", kY}, {1, "b", kB}};
        std::vector<Button> v;
        for (const auto& p : kPanel)
            if (const char* w = fe9_ctrlinfo_word(p.word)) v.push_back({kPanelFirst + p.word, w, p.control});
        if (v.empty() && fe9_unitmenu_window()) v.push_back({kPanelFirst + 1, "Back", "b"});
        if (v.empty()) return;
        gMapAt = gFrameNo;
        if (const int hit = row(v, width() + side() - kEdge, kH - kEdge - kPlate))
            for (const auto& p : kPanel)
                if (hit == kPanelFirst + p.word) fe9_input_tap(p.bits);
        return;
    }
    const float x1 = width() + side() - kEdge, y = kH - kEdge - kPlate;
    gMapAt = gFrameNo;
    std::vector<Button> v;
    const bool unit = free && fn_800AA794();
    if (free && !moving) {
        v.push_back({kNext, "Next Unit", "x"});
        v.push_back({kStatus, "Status", "y", false, unit});
        v.push_back({kDanger, "Danger Zone", "danger", fe9_setting_bool("map.danger_zone", 0) != 0});
        if (fe9_rewind_enabled()) v.push_back({kRewind, "Rewind", "rewind", false, fe9_rewind_count() > 1});
        v.push_back({kMap, "Map Menu", "z"});
        v.push_back({kEnd, ms() < sure ? "End Turn?" : "End Turn", "", ms() < sure});
    } else {
        if (moving) {
            v.push_back({kStatus, "Status", "y"});
            v.push_back({kDanger, "Danger Zone", "danger", fe9_setting_bool("map.danger_zone", 0) != 0});
        }
        v.push_back({kBack, "Back", "b"});
    }
    int hit = row(v, x1, y);
    if (hintsAt(true) && free) {
        const float y2 = y - kPlate - kGap;
        std::vector<Button> w;
        if (!moving) {
            w.push_back({kConditions, "Conditions", "start"});
            if (fe9_checkpoints_enabled()) {
                w.push_back({kSave, "Save", "checkpoint_save", false, fe9_checkpoint_ready() != 0});
                w.push_back({kLoad, "Load", "checkpoint_load"});
            }
        }
        w.push_back({kTurbo, "Turbo", "turbo", fe9_input_turbo() != 0});
        w.push_back({kMods, "Mods", "menu"});
        float x0;
        if (const int h = row(w, x1, y2, &x0)) hit = h;
        camera(x0 - 4, y2);
    } else {
        fe9_input_camera(0, 0);
    }
    if (hit && hit != kEnd) sure = 0;
    switch (hit) {
    case kNext: fe9_input_tap(kX); break;
    case kStatus: if (moving) fe9_unitmenu_look(); fe9_input_tap(kY); break;
    case kConditions: fe9_input_tap(kStart); break;
    case kMap: fe9_input_tap(kZ); break;
    case kBack: fe9_input_tap(kB); break;
    case kDanger: fe9_mods_danger_key(); break;
    case kRewind: fe9_mods_rewind_key(); break;
    case kSave: fe9_checkpoint_key(0); break;
    case kLoad: fe9_checkpoint_key(1); break;
    case kTurbo: fe9_input_turbo_key(); sound("SFX_SYS_SELECT1"); break;
    case kMods: fe9_mods_menu_toggle(); break;
    case kEnd:
        if (ms() >= sure) {
            sure = ms() + 3000;
            sound("SFX_SYS_SELECT1");
        } else {
            sure = 0;
            fe9_map_menu_end();
            fe9_input_tap(kZ);
        }
        break;
    }
}

void battle() {
    if (!fe9_encounter_on() || !fe9_setting_bool("speed.display", 1)) return;
    gBattleAt = gFrameNo;
    std::vector<Button> v;
    const float f = fe9_setting_float("speed.hold", 3.f);
    if (f > 1.f) {
        char t[24];
        snprintf(t, sizeof t, "Speed %gx", fe9_encounter_fast() ? f : 1.f);
        v.push_back({kSpeed, t, "a", fe9_encounter_fast() != 0});
    }
    if (fe9_setting_bool("speed.pause", 1)) v.push_back({kPause, fe9_encounter_paused() ? "Resume" : "Pause", "x", fe9_encounter_paused() != 0});
    v.push_back({kSkip, "Skip", "start"});
    switch (row(v, width() + side() - kEdge, kH - kEdge - kPlate)) {
    case kSpeed: fe9_encounter_click(0); sound("SFX_SYS_SELECT1"); break;
    case kPause: fe9_encounter_click(1); break;
    case kSkip: fe9_input_tap(kStart); break;
    }
}

/* the buttons the game's own texts name ("#P028Back": an icon's number, then what it does) are for the mouse too */
struct Prompt { int bits; float x0, y0, x1, y1; };
std::vector<Prompt> gPrompts;

int promptBits(int icon, const std::string& label) {
    switch (icon) {
    case 0x27: return kA;
    case 0x28: return kB;
    case 0x2A: return kY;
    case 0x2B: return kX;
    case 0x2D: case 0x2E: return 0x40;
    case 0x2F: case 0x30: return 0x20;
    case 0x32: return kStart;
    case 0x33: case 0x34: return kZ;
    case 0x35: return label.rfind("Next", 0) == 0 ? 0x4 : 0;   /* the direction goes to the next one; "Select" does nothing */
    case 0x36: return label.rfind("Next", 0) == 0 ? 0x2 : 0;
    }
    return 0;
}

void prompts() {
    const float k = width() / 608;
    for (const Prompt& p : gPrompts) {
        const int id = 0x10000000 | p.bits << 12 | std::clamp((int)p.x0, 0, 0xFFF);
        const float x0 = p.x0 * k - 2, x1 = p.x1 * k + 1;
        if (fe9_hud_zone(id, x0, p.y0, x1, p.y1)) fe9_input_tap(p.bits);
        if (gOver == id) rect(x0, p.y0, x1, p.y1, rgba(246, 226, 160, gHeld == id ? 90 : 50));
    }
    gPrompts.clear();
}

/* a conversation: Start leaves the whole scene; one in a fight only goes on with B */
void scene() {
    static int since = -1;
    if (!fn_8000C0C0(lbl_8028FE50)) return (void)(since = -1);
    if (since < 0) since = gFrameNo;
    if (gFrameNo - since < 20) return;
    const bool fight = fe9_encounter_fight();
    if (row({{kSkip, "Skip", fight ? "b" : "start"}}, width() + side() - kEdge, kEdge)) fe9_input_tap(fight ? kB : kStart);
}
}  // namespace

bool fe9_hud_zone(int id, float x0, float y0, float x1, float y1) {
    const float W = width();
    gRects.insert(gRects.end(), {x0 / W, y0 / kH, x1 / W, y1 / kH});
    gIds.push_back(id);
    return gClicked == id;
}

extern "C" {
int fe9_hud_map(void) { return gFrameNo - gMapAt <= 2; }
/* node: a text of the 2D draw list (+0x10 place, +0x1C scale); state: +0 flags, +0x40 matrix */
void fe9_prompt_text(const void* text, const void* node, const void* state) {
    const char* const s = (const char*)text;
    if (!strstr(s, "#P0") || gPrompts.size() > 40) return;
    float at[2], scale, m[8] = {1, 0, 0, 0, 0, 1, 0, 0};
    uint16_t flags;
    memcpy(at, (const uint8_t*)node + 0x10, 8), memcpy(&scale, (const uint8_t*)node + 0x1C, 4);
    memcpy(&flags, state, 2);
    if (!(flags & 0x800)) memcpy(m, (const uint8_t*)state + 0x40, sizeof m);
    auto placeX = [&](size_t n) { return at[0] + (float)fn_80010B78(std::string(s, n).c_str(), -1, scale); };
    std::vector<Prompt> found;
    for (const char* p = s; (p = strstr(p, "#P0"));) {
        const char* const next = strstr(p + 2, "#P0");
        const size_t from = p - s, end = next ? next - s : strlen(s);
        const int icon = (int)strtol(std::string(p + 3, 2).c_str(), nullptr, 16);
        std::string label(p + 5, s + end);
        size_t to = end;
        while (label.size() && (label.back() == ' ' || label.back() == '/')) label.pop_back(), to--;
        for (size_t c; (c = label.rfind("#C")) != std::string::npos && c + 4 >= label.size();) {   /* a colour before the next icon */
            to -= label.size() - c, label.resize(c);
            while (label.size() && label.back() == ' ') label.pop_back(), to--;
        }
        const float x0 = placeX(from), x1 = placeX(to), y0 = at[1], y1 = y0 + 24 * scale;
        const int bits = promptBits(icon, label);
        const Prompt q{bits, m[0] * x0 + m[1] * y0 + m[3], m[4] * x0 + m[5] * y0 + m[7], m[0] * x1 + m[1] * y1 + m[3], m[4] * x1 + m[5] * y1 + m[7]};
        if (found.size() && found.back().bits == bits && icon == 0x34) found.back().x1 = q.x1;   /* Z is two icons */
        else if (bits) found.push_back(q);
        p += 5;
    }
    for (const Prompt& f : found) {
        bool same = false;
        for (const Prompt& p : gPrompts) same |= p.bits == f.bits && std::fabs(p.x0 - f.x0) < 2 && std::fabs(p.y0 - f.y0) < 2;
        if (!same) gPrompts.push_back(f);
    }
}
int fe9_hud_battle(void) { return gFrameNo - gBattleAt <= 2; }

void fe9_hud_frame(int drawUi) {
    gFrameNo++;
    fe9_unitmenu_frame();
    gRects.clear(), gIds.clear();
    gClicked = fe9_mouse_zone_click(), gOver = fe9_mouse_zone_at(), gHeld = fe9_mouse_zone_held();
    if (mouse()) {
        begin(drawUi);
        fe9_unitmenu_draw(gOver, gClicked);
        if (buttons()) map(), battle(), scene();
        prompts();
        end(drawUi);
    } else {
        fe9_input_camera(0, 0);
        gPrompts.clear();
    }
    fe9_mouse_zones(gRects.data(), gIds.data(), (int)gIds.size());
}
}
