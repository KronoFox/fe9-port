/* extras.cpp: Maniac and the Japanese disc, everything unlocked.
 *
 *   disc.japan = <image or extracted folder>   the Japanese disc (Souen no Kiseki)
 *   movies.japanese = on                       its movies: Japanese voices
 *   extras.unlock = on                         extras, gallery and trial maps without a cleared
 *                                              game or a Game Boy Advance; fixed growth at New Game
 *
 * Maniac is difficulty 2 of this engine: the American build kept its code (shop lists, bonus EXP,
 * script checks) but lost the choice at New Game, and its enemy lists (dispos_m.bin) are those of
 * Difficult. The lists of the Japanese disc are read as dispos_maniac.bin (dvd_dol.cpp). The
 * Japanese difficulties Normal, Hard, Maniac are 0, 1, 2; the American Easy, Normal, Difficult
 * are 3, 0, 1.
 * Unlocking changes what the menus read, never the system data in the save. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

#include "fe9/datamod.h"
#include "fe9/extras.h"
#include "fe9/mods.h"

extern "C" {
extern uint8_t lbl_80330708[];                /* the game's state: +0xA6 difficulty */
int fe9_dvd_exists(const char* path);         /* dvd_dol.cpp */
int fe9_choose_disc(const char* prompt, char* out, int n);   /* app_mac.cpp: the file dialog, blocks; 0 = cancelled */
}

namespace {
std::atomic<bool> gChoosing{false}, gReady{false};
std::mutex gLock;
std::string gChosen;   /* under gLock */
std::string gError;    /* game thread: why the Japanese disc was not taken */

#ifdef FE9_AURORA   /* the menu is part of the graphics build */
void chooseJapan() {
    if (gChoosing.exchange(true)) return;
    std::thread([] {
        char p[4096];
        if (fe9_choose_disc("Choose your Souen no Kiseki disc image (Japan, GFEJ01)", p, sizeof p)) {
            std::lock_guard<std::mutex> g(gLock);
            gChosen = p;
            gReady = true;
        }
        gChoosing = false;
    }).detach();
}
#endif
}  // namespace

extern "C" {

int fe9_difficulties(void) { return fe9_dvd_japan() ? 4 : 3; }

/* fn_80041514: the enemy list of the higher difficulties. Without the Japanese disc a Maniac save
   goes on with the American list. */
void fe9_maniac_list(char* path) {
    char* f = strstr(path, "dispos_m.bin");
    if (lbl_80330708[0xA6] != 2 || !f) return;
    const std::string own = std::string(path, (size_t)(f - path)) + "dispos_maniac.bin";
    if (own.size() <= 40 && fe9_dvd_exists(own.c_str())) strcpy(path, own.c_str());
}

/* fn_80013E24. The scripts of the two discs differ for Maniac in one place: chapter 30's second
   reinforcement is group bmap30_z04_m of the Japanese list, the American script asks for
   bmap30_z03_m again. Its string is the last letter of the unused bmap30_z04_h; the bytecode's
   operand is the string's offset in the pool at 0x2C. */
void fe9_maniac_script(uint8_t* cmb) {
    static const uint8_t kCall[] = {0x1D, 0x0B, 0xF8, 0x1D, 0x0C, 0x05, 0x1D, 0x0C};
    if (strcmp((const char*)cmb + 4, "C30.cmb") || memcmp(cmb + 0x2593, kCall, sizeof kCall)) return;
    const bool on = lbl_80330708[0xA6] == 2 && fe9_dvd_japan();
    cmb[0x259B] = on ? 0x05 : 0x12;
    cmb[0x2C + 0xC05 + 11] = on ? 'm' : 'h';
}

int fe9_unlocked(void) { return fe9_setting_bool("extras.unlock", 0); }
/* 1, 2, 4: cleared on Easy, Normal, Difficult; 8, 0x10, 0x20: linked with the three GBA games */
uint32_t fe9_clear_flags(uint32_t system) { return fe9_unlocked() ? system | 0x3F : system; }

void fe9_extras_frame(void) {   /* disc.japan itself is opened with the game's disc (dvd_dol.cpp) */
    if (!gReady.exchange(false)) return;
    std::string p;
    {
        std::lock_guard<std::mutex> g(gLock);
        p = gChosen;
    }
    gError.clear();
    if (fe9_dvd_open_japan(p, &gError)) fe9_setting_set("disc.japan", p.c_str());
    else fprintf(stderr, "fe9-extras: %s: %s\n", p.c_str(), gError.c_str());
}

}  // extern "C"

#ifdef FE9_AURORA
void fe9_rows_extras(GRows& r) {
    const bool japan = fe9_dvd_japan() != 0;
    r.push_back(grow_toggle("Unlock everything", "extras.unlock",
                            "Sound room, gallery, trial maps and fixed growth, without clearing the game first."));
    GRow d = grow_action(japan ? "Japanese disc" : "Choose Japanese Disc...", chooseJapan,
                         "Souen no Kiseki: adds the difficulty Maniac to New Game, and Japanese voices for the movies.");
    if (japan) d.names = {"Ready"};
    d.enabled = !japan && !gChoosing;
    r.push_back(d);
    if (!gError.empty()) r.push_back(grow_info(gError, true));
    GRow v = grow_toggle("Japanese movie voices", "movies.japanese", "From the next movie on.");
    v.enabled = japan;
    r.push_back(v);
}
#endif
