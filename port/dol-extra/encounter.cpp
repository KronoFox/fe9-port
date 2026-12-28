/* encounter.cpp: fast-forward and pause during a fight or a staff, in 3D or on the map, as in the
 * newer Fire Emblem games: hold A = faster, X = pause, X or Start = go on.
 *
 *   speed.hold = 1 | 2 | 3 | 4     3     clock factor while A is held (1 = off)
 *   speed.pause = on | off         on    X pauses
 *   speed.display = on | off       on    speed and buttons at the bottom right of a fight (gamemenu.cpp)
 *
 * The buttons are taken from the controller status the game is about to read (PADRead), so they
 * follow the bindings of the Controls page. The game itself has no use for A and X there; A still
 * reaches it (a held A also ends its short waits), X does not. A counts as held after kHold: a tap
 * that closes a window must not last three times as many game frames.
 *
 * A pause stops the game between two steps of its main loop (fn_80006754, right after the picture
 * went out). That picture stays: frames begun during the pause do not clear it (aurora_keep_picture),
 * and one more frame boundary at the end gives the game its cleared one back. Sound, window and mod
 * menu go on. */
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

#include "fe9/encounter.h"
#include "fe9/mods.h"

extern "C" {
extern uint8_t lbl_802847EC[];   /* +0x24 E_AttackSeq, +0xAC E_FragSeq: the attacks of the map, with EXP and level-up windows */
extern uint8_t lbl_80284668[];   /* E_KiriEnt: 3D battle; +0xF8 E_RodSeq: staves on the map */
extern uint8_t lbl_80289C54[];   /* E_OnBtSeq: fight on the map */
extern uint8_t lbl_8028FE50[], lbl_8028C678[];   /* E_Talk, E_ movie player */
extern uint32_t lbl_803682A4;                    /* 2: the last step's picture is not out yet */
void* fn_8000C0C0(void* script);                 /* first proc running this script */
int64_t OSGetTime(void);
uint32_t PADRead(void* status);
void VIFlush(void);
void VIWaitForRetrace(void);
}

namespace {
constexpr auto kHold = std::chrono::milliseconds(150);
constexpr uint16_t kA = 0x0100, kX = 0x0400, kStart = 0x1000;
std::atomic<bool> gOn{false}, gFast{false}, gPaused{false};
std::atomic<bool> gStay{false};   /* clicked faster: stays so for the next fights too */
std::atomic<bool> gPauseClick{false};
bool gKept;   /* the open frame still holds the last picture */

bool alive(uint8_t* script) { return fn_8000C0C0(script) != nullptr; }
bool fight() {
    return alive(lbl_802847EC + 0x24) || alive(lbl_802847EC + 0xAC) || alive(lbl_80284668 + 0xF8) || alive(lbl_80289C54) || alive(lbl_80284668);
}
/* a conversation in the middle of a fight has its own use for the buttons */
bool encounter() { return !alive(lbl_8028FE50) && !alive(lbl_8028C678) && fight(); }
}  // namespace

extern "C" {

int fe9_encounter_on(void) { return gOn; }
int fe9_encounter_fight(void) { return fight(); }
void fe9_encounter_click(int pause) {
    if (!gOn) return;
    if (pause) gPauseClick = true;   /* with the next PADRead, like X: in the middle of a picture it would keep an empty one */
    else gStay = !gStay;
}
int fe9_encounter_fast(void) { return gFast; }
int fe9_encounter_paused(void) { return gPaused; }
int fe9_encounter_keep(void) { return gKept = gPaused; }
float fe9_encounter_factor(void) { return gFast ? fe9_setting_float("speed.hold", 3.f) : 1.f; }

void fe9_encounter_pad(void* status, int taken) {
    using clk = std::chrono::steady_clock;
    static bool xHeld, xOurs;
    static clk::time_point aSince;
    uint16_t& button = *(uint16_t*)status;
    const bool on = !taken && encounter();
    gOn = on;
    const bool a = button & kA, x = button & kX;
    const auto now = clk::now();
    if (!a) aSince = now;
    gFast = on && (gStay || now - aSince >= kHold) && fe9_setting_float("speed.hold", 3.f) > 1.f;
    if (x && !xHeld && on && fe9_setting_bool("speed.pause", 1)) xOurs = true, gPaused = !gPaused;
    if (gPauseClick && on) gPaused = !gPaused;
    gPauseClick = false;
    if (!x) xOurs = false;
    if (xOurs) button &= ~kX;
    xHeld = x;
    if (!on || (button & kStart)) gPaused = false;   /* the mod menu opened; Start goes on too */
}

long long fe9_encounter_wait(void) {
    if ((!gPaused && !gKept) || lbl_803682A4 & 2) return 0;
    const long long start = OSGetTime();
    while (gPaused) {
        VIFlush();
        VIWaitForRetrace();
        uint8_t status[4 * 12];
        PADRead(status);
    }
    if (gKept) VIFlush();
    return OSGetTime() - start;
}

}  // extern "C"

#ifdef FE9_AURORA   /* the menu is part of the graphics build */
void fe9_rows_encounter(GRows& r) {
    r.push_back(grow_choice("Hold A in battle", "speed.hold", {"1", "2", "3", "4"}, {"Off", "2x", "3x", "4x"},
                            "Speed of fights and staves while A is held.", "3"));
    r.push_back(grow_toggle("X pauses battle", "speed.pause", "X stops a fight, X again goes on.", 1));
    r.push_back(grow_toggle("Battle speed display", "speed.display", "The speed and its buttons, bottom right in battle.", 1));
}
#endif
