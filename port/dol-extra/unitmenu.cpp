/* unitmenu.cpp: with the mouse, a selected unit's commands stand beside it at once, in the look of the
   game's own unit menu, while the squares it can reach stay clickable (docs/port/P7_APP.md "Mouse").

     input.unit_menu = beside | game     beside    game: the menu at its place at the right

   - Choosing where to go (player-phase script lbl_80284AC8, label 4: fn_80028FE4 every frame): the entries
     of the unit menu's definition lbl_80367414 say themselves whether they are there where the unit stands
     (their state functions build target lists on the map's work layers, so those are put back afterwards).
     A click on one goes on like A on the unit's own square (label 5), and the game's menu that opens then
     chooses that entry unseen. Back from what it opened: the same picture again, not the game's menu.
     Move, the first one, only puts the menu away, so that no square is hidden; Back brings it back.
   - A click on a square goes there as ever; the game's menu then opens beside the unit, three quarters
     of its size. With keys it does too; a controller has it at the right, as on the console.
   - A click on another unit that can still act selects that one.
   - A click on an enemy that some reachable square brings into reach walks there and chooses Attack; the
     target choice starts on that enemy. So does A on it, with a controller or with keys.
   All on the game thread. */
#include "fe9/endian.h"
#include "fe9/host.h"
#include "fe9/mods.h"
#include "fe9/mouse.h"
#include "fe9/gamemenu.h"
#include "fe9/ui.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

extern "C" {
int fe9_app_automated(void);
extern uint8_t lbl_802EF4C8[];    /* the action being made: +0 unit, +8 command, +0xB/+0xC from, +0xD/+0xE to, +0x12 second move, +0x16 done */
extern uint8_t lbl_802EF4E0[];    /* target list: count, entries of 0x14 bytes from +8 (x, y) */
extern uint8_t lbl_802CA518[];    /* map: +0xD unit ids, +0x610E move costs (s16), 64 per row, and work layers */
extern uint8_t lbl_802B14E4[];    /* units of 0x280 bytes, id - 1 */
extern uint8_t lbl_80330708[];    /* game state: map cursor +0x524 / +0x528 */
extern uint8_t* lbl_80367240;     /* pad: +4 held, +8 held before */
extern uint32_t lbl_80367110;     /* 0x80 input locked, 0x20 a tutorial demonstration plays the pad */
extern uint32_t lbl_80367414[], lbl_8036737C[];   /* unit menu, map menu: +0 entry list, +4 vtable */
extern uint32_t lbl_803673AC, lbl_80367370;       /* entry objects: Attack, the map menu's End */
extern uint8_t lbl_8032B2B8[];    /* the way shown: x, y (+0x40), the last one's number (+0x100) */
const uint32_t* fn_80037BBC(void* unit, int i);                     /* its item i */
uint64_t* fn_8001CB64(const void* item);                            /* what it is: 1 a weapon */
int fn_8009339C(void* unit, void* item);                            /* can use it */
void fn_8002C034(void* unit, void* item);                           /* the enemies it reaches with it */
void fn_8014CBD8(void* state, float x, float y);                    /* the map cursor to (x, y) */
void fn_800F0C30(signed char x, signed char y, signed char move);   /* the way starts again at (x, y) */
void fn_800F0BFC(int x, int y);                                     /* ... goes on to (x, y) */
signed char fn_8003A398(void* unit);                                /* its movement */
void fn_8000C070(void* proc, int label);
void fn_8004A1F0(void);                                             /* the reachable squares away */
void fn_800919D8(void);                                             /* the plate "Move" away */
int fn_800AA304(signed char x, signed char y);                      /* reachable */
int fn_800284B4(void* unit);                                        /* 6: own, can act; 2: an enemy */
void* fn_800AA794(void);                                            /* the unit under the cursor */
void fn_8002297C(void* map);
uint8_t* fn_8000B908(uint8_t id);
float fn_8002300C(void* map, signed char x, signed char y, int corner);
float fe9_wide_shift(void);
}

namespace {
constexpr float kSc = 0.75f;            /* of the game's size */
constexpr int kW = 120, kRow = 32, kTop = 20;   /* the game's menu: window width, rows, the first one's text */
constexpr int kMove = 99;               /* Entry::index of Move: not one of the definition's */
constexpr int kMap = 0x24EF0, kList = 502 * 4, kCtx = 0x18;
bool trace() {
    static const bool t = getenv("FE9_TRACE_MOUSE") != nullptr;
    return t;
}

struct Entry { int index; bool on; std::string name; };
std::vector<Entry> gList;
uint8_t* gUnit;                /* the one the list is for */
int gNow, gTick = -1000;       /* pictures; the last with the squares shown */
int gPick = -1;                /* clicked entry (index in the definition) */
bool gMove;                    /* Move was clicked: only the squares */
int8_t gMoveSecond;            /* ... in the first or the second move of this unit */
int gAuto = -1;                /* the game's menu chooses it */
bool gDirect;                  /* ... without a step: back from it is back to the squares */
uint8_t* gMenu;                /* the game's menu standing beside the unit */
uint32_t gMenuDef;             /* its definition: the next window can get the same memory */
int gAct;                      /* fe9_menu_auto: 1 choose, 2 back, 3 done; the menu is not shown */
bool gLeft;                    /* its side */
void* gSwitch;
int gSwitchAt;
int gTargetX = -1, gTargetY = -1, gTargetAt;   /* the enemy clicked */
int gEndTurnAt = -1000;        /* End Turn clicked: the map menu that opens now chooses End */
bool gQuiet;                   /* the choice just made: without its sound */
int gWindowAt = -1000;         /* the last picture with a menu window of the game */
uint8_t* gMapMenu;

uint32_t menuDef(const void* menu) {
    uint32_t d;
    memcpy(&d, (const uint8_t*)menu + 0x3C, 4);
    return d;
}
bool ours(const void* menu) { return gMenu && menu == gMenu && menuDef(menu) == gMenuDef; }
uint8_t* unitNow() {
    uint32_t p;
    memcpy(&p, lbl_802EF4C8, 4);
    return p ? (uint8_t*)fe9_p32(p) : nullptr;
}
bool allowed() {
    static const char* const env = getenv("FE9_HUD");   /* scripted runs stay as they were without it */
    static const bool on = env ? *env != '0' : !fe9_app_automated();
    return on;
}
bool beside() {
    return allowed() && strcmp(fe9_setting_str("input.unit_menu", "beside"), "game") != 0;
}
/* function n of a game object's table (its words 0 and 1 are not functions) */
void* slot(const void* obj, int n) {
    uint32_t vt, f;
    memcpy(&vt, obj, 4);
    memcpy(&f, (uint8_t*)fe9_p32(vt) + 8 + 4 * n, 4);
    return fe9_p32(f);
}
void* entryAt(int i) {
    uint32_t p;
    memcpy(&p, (uint8_t*)fe9_p32(lbl_80367414[0]) + 4 * i, 4);
    return p ? fe9_p32(p) : nullptr;
}
int entryState(void* e, int i) { return ((int (*)(void*, uint8_t))slot(e, 7))(e, (uint8_t)i) & 0xFF; }   /* 0 there, 1 chosen first, 2 grey, 3 not there */

/* asks the commands without leaving a trace in the map's layers */
struct Ask {
    std::vector<uint8_t> map{lbl_802CA518, lbl_802CA518 + kMap}, list{lbl_802EF4E0, lbl_802EF4E0 + kList};
    uint8_t ctx[kCtx];
    uint8_t* unit = unitNow();
    uint8_t x = unit[0x19E], y = unit[0x19F];
    Ask() { memcpy(ctx, lbl_802EF4C8, kCtx); }
    void stand(int tx, int ty) { unit[0x19E] = lbl_802EF4C8[0xD] = (uint8_t)tx, unit[0x19F] = lbl_802EF4C8[0xE] = (uint8_t)ty; }
    ~Ask() {
        memcpy(lbl_802CA518, map.data(), kMap);
        memcpy(lbl_802EF4E0, list.data(), kList);
        memcpy(lbl_802EF4C8, ctx, kCtx);
        unit[0x19E] = x, unit[0x19F] = y;
    }
};

void ask() {
    gList.clear();
    gUnit = unitNow();
    if (!gUnit) return;
    bool room = false;   /* a square to go to */
    for (int i = 0; i < 64 * 64 && !room; i++)
        room = i != (int8_t)gUnit[0x19E] + 64 * (int8_t)gUnit[0x19F] && fn_800AA304((signed char)(i & 63), (signed char)(i >> 6));
    if (room) gList.push_back({kMove, true, "Move"});
    Ask a;
    a.stand(a.x, a.y);
    for (int i = 0; void* e = entryAt(i); i++) {
        const int s = entryState(e, i);
        if (s == 3) continue;
        const char* n = ((const char* (*)(void*))slot(e, 1))(e);
        gList.push_back({i, s != 2, n ? n : "?"});
    }
    if (trace()) {
        std::string t;
        for (const Entry& e : gList) t += (t.empty() ? "" : ", ") + e.name + (e.on ? "" : " (grey)");
        fprintf(stderr, "fe9-unit: at %d,%d: %s\n", a.x, a.y, t.c_str());
        for (int i = 0; i < 0x9F; i++)
            if (const uint8_t* u = lbl_802B14E4 + i * 0x280; *(const uint32_t*)(u + 0x188) && fn_800284B4((void*)u) == 2)
                fprintf(stderr, "fe9-unit: enemy %d at %d,%d\n", i + 1, (int8_t)u[0x19E], (int8_t)u[0x19F]);
    }
}

/* where the unit stands on the picture (picture units); false: not known now */
struct Box { float x0, y0, x1, y1; };
bool unitBox(const uint8_t* unit, float W, Box& b) {
    const int x = (int8_t)unit[0x19E], y = (int8_t)unit[0x19F];
    b = {1e9f, 1e9f, -1e9f, -1e9f};
    for (int c = 0; c < 8; c++) {
        const int ox = c & 1, oy = c >> 1 & 1;
        float u, v;
        if (!fe9_mouse_point_uv((float)(x + ox), (float)(y + oy), fn_8002300C(lbl_802CA518, (signed char)x, (signed char)y, c & 3) + (c & 4 ? 1.1f : 0.f), &u, &v)) return false;
        b.x0 = std::min(b.x0, u * W), b.x1 = std::max(b.x1, u * W);
        b.y0 = std::min(b.y0, v * fe9ui::kH), b.y1 = std::max(b.y1, v * fe9ui::kH);
    }
    return true;
}
/* beside the unit, on the side that hides fewer reachable squares, else where there is room */
bool place(const uint8_t* unit, float W, float side, float w, float h, bool choose, bool& left, float& X, float& Y) {
    Box b;
    if (!unitBox(unit, W, b)) return false;
    const float gap = 8, lo = -side + 8, hi = W + side - 8 - w;
    Y = std::clamp((b.y0 + b.y1 - h) * 0.5f, 8.f, fe9ui::kH - 8 - h - (fe9_hud_map() ? 46.f : 0.f));
    const float at[2] = {b.x1 + gap, b.x0 - gap - w};
    if (choose) {
        int hidden[2] = {};
        for (int y = std::max(0, (int8_t)unit[0x19F] - 6); y <= std::min(63, (int8_t)unit[0x19F] + 6); y++)
            for (int x = std::max(0, (int8_t)unit[0x19E] - 6); x <= std::min(63, (int8_t)unit[0x19E] + 6); x++) {
                float u, v;
                if (!fn_800AA304((signed char)x, (signed char)y) || !fe9_mouse_tile_uv(x, y, &u, &v)) continue;
                for (int s = 0; s < 2; s++) hidden[s] += u * W >= at[s] && u * W < at[s] + w && v * fe9ui::kH >= Y && v * fe9ui::kH < Y + h;
            }
        left = hidden[1] + 1 < hidden[0];
    }
    if (at[0] > hi) left = true;
    if (at[1] < lo) left = false;
    X = std::clamp(at[left], lo, hi);
    return true;
}
/* the game's menu there: its place is that of the unscaled window, which shrinks around its middle */
void placeMenu(bool choose) {
    uint8_t* unit = unitNow();
    if (!gMenu || !unit) return;
    int16_t r[4];
    memcpy(r, gMenu + 0x30, 8);
    const int n = (int8_t)gMenu[0x60];
    const float W = fe9ui::kH * 4 / 3, k = 608.f / W, side = fe9_wide() ? W / 6 : 0;
    float x, y;
    if (!place(unit, W, side, kW * kSc / k, (n * kRow + 32) * kSc, choose, gLeft, x, y)) return;
    r[0] = (int16_t)std::lround(x * k - (1 - kSc) * r[2] / 2), r[1] = (int16_t)std::lround(y - (1 - kSc) * r[3] / 2);
    memcpy(gMenu + 0x30, r, 4);
}

uint32_t pressed() {
    uint32_t now, before;
    memcpy(&now, lbl_80367240 + 4, 4);
    memcpy(&before, lbl_80367240 + 8, 4);
    return now & (now ^ before);
}
void cursorTo(int x, int y) {
    fn_8014CBD8(lbl_80330708, (float)x, (float)y);
    fe9_mouse_cursor_set();
}
/* as A on the square (x, y) */
void go(void* proc, int x, int y) {
    const int8_t ux = (int8_t)gUnit[0x19E], uy = (int8_t)gUnit[0x19F];
    if (x == ux && y == uy) fn_800F0C30(ux, uy, fn_8003A398(gUnit));
    else fn_800F0BFC(x, y);
    cursorTo(x, y);
    fn_8000C070(proc, 5);
    fn_8004A1F0();
    fn_800919D8();
    fe9ui::sound("SFX_SYS_SELECT1");
}

/* the square to attack (tx, ty) from: where the way shown ends, the unit's own, else the nearest */
bool attackSquare(int tx, int ty, int& bx, int& by) {
    struct Sq { int x, y, cost; };
    std::vector<Sq> sq;
    const int ux = (int8_t)gUnit[0x19E], uy = (int8_t)gUnit[0x19F], len = (int8_t)lbl_8032B2B8[0x100];
    const int wx = (int8_t)lbl_8032B2B8[len], wy = (int8_t)lbl_8032B2B8[0x40 + len];
    int32_t mw, mh;
    memcpy(&mw, lbl_802CA518, 4), memcpy(&mh, lbl_802CA518 + 4, 4);
    for (int y = 0; y < mh && y < 64; y++)
        for (int x = 0; x < mw && x < 64; x++) {
            if (std::abs(x - tx) + std::abs(y - ty) > 12 || !fn_800AA304((signed char)x, (signed char)y)) continue;
            int16_t c;
            memcpy(&c, lbl_802CA518 + 0x610E + 2 * (x + 64 * y), 2);
            sq.push_back({x, y, x == wx && y == wy ? -2 : x == ux && y == uy ? -1 : (int)c});
        }
    std::stable_sort(sq.begin(), sq.end(), [](const Sq& p, const Sq& q) { return p.cost < q.cost; });
    Ask a;
    for (const Sq& s : sq) {
        a.stand(s.x, s.y);
        for (int i = 0; i < 4; i++) {
            const uint32_t* item = fn_80037BBC(gUnit, i);
            if (!item || !*item) break;
            if (!(*fn_8001CB64(item) & 1) || !fn_8009339C(gUnit, fe9_p32(*item))) continue;   /* a weapon it can use */
            fn_8002C034(gUnit, fe9_p32(*item));
            int32_t n;
            memcpy(&n, lbl_802EF4E0, 4);
            for (int k = 0; k < n && k < 100; k++)
                if ((int8_t)lbl_802EF4E0[8 + k * 0x14] == tx && (int8_t)lbl_802EF4E0[9 + k * 0x14] == ty) return bx = s.x, by = s.y, true;
        }
    }
    return false;
}
}  // namespace

extern "C" {

int fe9_unitmenu_shown(void) { return gNow - gTick <= 1 && !gMove && !(lbl_80367110 & 0x20) && fe9_mouse_last() && beside() && !gList.empty(); }

int fe9_unitmenu_window(void) { return gNow - gWindowAt <= 1; }
int fe9_unitmenu_moving(void) { return gNow - gTick <= 1; }
void fe9_unitmenu_look(void) {
    if (gUnit) cursorTo((int8_t)gUnit[0x19E], (int8_t)gUnit[0x19F]);
}

void fe9_unitmenu_frame(void) { gNow++; }

void fe9_unitmenu_draw(int over, int click) {
    if (!fe9_unitmenu_shown()) return;
    using namespace fe9ui;
    const float w = kW * kSc * width() / 608, h = ((float)gList.size() * kRow + 32) * kSc, row = kRow * kSc;
    float x, y;
    static bool left;
    static const uint8_t* unit;
    static int since;
    const bool fresh = unit != gUnit || gNow - since > 2;
    unit = gUnit, since = gNow;
    if (!place(gUnit, width(), side(), w, h, fresh, left, x, y)) return;
    window(x, y, x + w, y + h, kSc);
    fe9_hud_zone(1000, x, y, x + w, y + h);   /* the window's edge: not the map below it */
    float ry = y + kTop * kSc - 3 * kSc;
    for (const Entry& e : gList) {
        const int id = 1001 + e.index;
        fe9_hud_zone(id, x, ry, x + w, ry + row);
        if (over == id && e.on) bar(x + 5 * kSc, ry - 1, x + w - 5 * kSc, ry + row - 5 * kSc, rgba(120, 226, 226, 90));
        text(x + (w - textW(e.name, kSc)) * 0.5f, ry + 3 * kSc, kSc, e.name, e.on ? kWhite : kGrey);
        if (click == id) {
            if (e.index == kMove) gMove = true, gMoveSecond = (int8_t)lbl_802EF4C8[0x12], sound("SFX_SYS_SELECT1");
            else if (e.on) gPick = e.index;
            else sound("SFX_SYS_ERROR1");
        }
        ry += row;
    }
}

int fe9_unit_move_tick(void* proc) {
    uint8_t* unit = unitNow();
    if (!unit) return 0;
    if (gNow - gTick > 1 || unit != gUnit) {   /* the squares are shown anew */
        gPick = gAuto = -1;
        gDirect = false, gMenu = nullptr, gAct = 0;
        if (unit != gUnit || gMoveSecond != (int8_t)lbl_802EF4C8[0x12]) gMove = false;   /* else back from the square it went to */
        if (beside()) ask();
        else gList.clear();
    }
    gUnit = unit;
    gTick = gNow;
    if (lbl_80367110 & 0xA0) return 0;
    if (gMove && !fe9_mouse_last()) gMove = false;   /* a controller took over: B is the game's */
    if (gMove && (pressed() & 0x200)) {
        gMove = false;
        fe9ui::sound("SFX_SYS_CANCEL1");
        return 1;
    }
    if (gPick >= 0) {
        gAuto = gPick, gPick = -1, gDirect = true;
        go(proc, (int8_t)unit[0x19E], (int8_t)unit[0x19F]);
        return 1;
    }
    if (!(pressed() & 0x100) || !allowed()) return 0;
    uint8_t* on = (uint8_t*)fn_800AA794();
    if (!on || on == unit) return 0;
    const int kind = fn_800284B4(on) & 0xFF;
    if (kind == 6 && !lbl_802EF4C8[0x12] && beside() && fe9_mouse_last()) {   /* another unit: that one instead (as B, then A on it) */
        gSwitch = on, gSwitchAt = gNow;
        fn_8002297C(lbl_802CA518);
        fn_8000C070(proc, 8);
        fn_8004A1F0();
        fn_800919D8();
        return 1;
    }
    if (kind == 2 && !lbl_802EF4C8[0x12]) {
        int bx, by, index = -1;
        for (int i = 0; void* e = entryAt(i); i++)
            if (e == (void*)&lbl_803673AC) index = i;
        const int tx = (int8_t)on[0x19E], ty = (int8_t)on[0x19F];
        if (index < 0 || !attackSquare(tx, ty, bx, by)) return 0;
        if (trace()) fprintf(stderr, "fe9-unit: attack %d,%d from %d,%d\n", tx, ty, bx, by);
        gAuto = index, gDirect = bx == (int8_t)unit[0x19E] && by == (int8_t)unit[0x19F];
        gTargetX = tx, gTargetY = ty, gTargetAt = gNow;
        go(proc, bx, by);
        return 1;
    }
    return 0;
}

void* fe9_unit_switch(void) {
    void* u = gSwitch;
    gSwitch = nullptr;
    gMove = false;   /* no unit is selected */
    if (!u || gNow - gSwitchAt > 60) return nullptr;
    cursorTo((int8_t)((uint8_t*)u)[0x19E], (int8_t)((uint8_t*)u)[0x19F]);
    return u;
}

/* mouse.cpp: the target choice starts on the enemy that was clicked */
int fe9_unit_target(int* x, int* y) {
    if (gTargetX < 0) return 0;
    *x = gTargetX, *y = gTargetY;
    gTargetX = -1;
    return gNow - gTargetAt < 60 * 60;
}

void fe9_unit_menu_opened(void* menu) {
    uint8_t* m = (uint8_t*)menu;
    gMenu = nullptr, gAct = 0, gMenuDef = menuDef(m);
    const uint8_t* c = lbl_802EF4C8;
    if (trace()) fprintf(stderr, "fe9-unit: menu %p opened, choice %d, direct %d\n", menu, gAuto, gDirect);
    if (gAuto >= 0) {
        for (int i = 0; i < (int8_t)m[0x60]; i++) {
            const uint8_t* e = fn_8000B908(m[0x40 + i]);
            if (e[0x3A] == gAuto && e[0x39] != 2) m[0x62] = m[0x63] = (uint8_t)i, gAct = 1;
        }
        gAuto = -1;
        if (!gAct) gDirect = false;
    } else {
        gTargetX = -1;
        if (gDirect && !c[0x16] && c[0xB] == c[0xD] && c[0xC] == c[0xE]) gAct = 2;
        gDirect = false;
    }
    if (!beside() || !fe9_input_by_key()) {
        if (gAct) gMenu = m;
        return;
    }
    gMenu = m;
    placeMenu(true);
}

void fe9_map_menu_end(void) { gEndTurnAt = gNow; }
void fe9_map_menu_opened(void* menu) {
    uint8_t* m = (uint8_t*)menu;
    gMapMenu = nullptr;
    const bool end = gNow - gEndTurnAt < 90;   /* later it is a menu the player opened */
    gEndTurnAt = -1000;
    if (!end) return;
    for (int i = 0; i < (int8_t)m[0x60]; i++) {
        uint32_t e;
        memcpy(&e, fn_8000B908(m[0x40 + i]) + 0x34, 4);
        if (e && fe9_p32(e) == (void*)&lbl_80367370) m[0x62] = m[0x63] = (uint8_t)i, gMapMenu = m;
    }
}

int fe9_menu_quiet(void) {
    const bool q = gQuiet;
    gQuiet = false;
    return q;
}
int fe9_menu_auto(void* menu) {
    if (ours(menu) && (gAct == 1 || gAct == 2)) {
        const int a = gAct;
        gAct = 3;
        if (trace()) fprintf(stderr, "fe9-unit: menu %p %s, cursor %d of %d\n", menu, a == 1 ? "chooses" : "goes back", ((uint8_t*)menu)[0x62], ((uint8_t*)menu)[0x60]);
        if (a == 2) gMenu = nullptr;
        gQuiet = true;
        return a;
    }
    if (menu == gMapMenu) return gMapMenu = nullptr, gQuiet = true, 1;
    return 0;
}

int fe9_menu_placed(const void* menu) { return ours(menu); }

float fe9_menu_scale(const void* menu) {
    gWindowAt = gNow;
    if (menu == gMapMenu && gMapMenu) return 0;
    if (!ours(menu)) return 1;
    if (gAct) return 0;
    placeMenu(false);
    return kSc;
}
void fe9_menu_unscale(const void* menu, float* x, float* y) {
    const float s = fe9_menu_scale(menu);
    if (s == 1.f) return;
    if (s == 0.f) return (void)(*x = *y = -10000);
    int16_t r[4];
    memcpy(r, (const uint8_t*)menu + 0x30, 8);
    *x = (*x - r[2] / 2) / s + r[2] / 2, *y = (*y - r[3] / 2) / s + r[3] / 2;
}

}  // extern "C"
