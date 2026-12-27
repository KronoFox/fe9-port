/* fe9/ui.h: drawing over the game with its own art (gamemenu.cpp), and what is made of it: the buttons
   for the mouse (hud.cpp) and the commands beside a selected unit (unitmenu.cpp). Game thread. C++
   Picture units: the 4:3 picture is width() x 448, in 16:9 it goes on side() beside it. */
#ifndef FE9_UI_H
#define FE9_UI_H

#include <cstdint>
#include <string>

namespace fe9ui {
constexpr uint32_t rgba(int r, int g, int b, int a = 255) { return (uint32_t)a << 24 | (uint32_t)b << 16 | (uint32_t)g << 8 | (uint32_t)r; }
constexpr uint32_t kWhite = rgba(255, 255, 255), kGold = rgba(246, 226, 160), kDim = rgba(215, 205, 200), kGrey = rgba(150, 146, 150);
constexpr float kH = 448;

void begin(int drawUi);   /* what is drawn until end() goes over the game, also in screenshots */
void end(int drawUi);
float width();
float side();

float lineH(float sc);
float textW(const std::string& s, float sc);
void text(float x, float y, float sc, const std::string& s, uint32_t col);
void rect(float x0, float y0, float x1, float y1, uint32_t col);
void line(float x0, float y0, float x1, float y1, float thick, uint32_t col);
void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t col);
void bar(float x0, float y0, float x1, float y1, uint32_t col);                            /* the highlight of a chosen row */
void window(float x0, float y0, float x1, float y1, float sc);                             /* the unit menu's: blue in a gold frame */
void plate(float x0, float y0, float x1, float y1, uint32_t tint);                         /* a name's: brown, gold ends */
void hand(float x, float y, float size);                                                   /* the gauntlet, its finger at (x, y) */
float key(const char* control, float x, float y, float h, uint32_t tint, bool draw);       /* the key bound to it; its width */
void sound(const char* name);                                                              /* SFX_SYS_... */
}  // namespace fe9ui

extern "C" {
void fe9_hud_frame(int drawUi);              /* hud.cpp: every frame without the mod menu */
int fe9_hud_map(void);                       /* its buttons stand on the map: the game's corner panel and our list need not */
int fe9_hud_battle(void);                    /* ... or in a fight */

/* unitmenu.cpp. Picture: the commands beside the unit, while it can still move */
void fe9_unitmenu_frame(void);                 /* every picture */
void fe9_unitmenu_draw(int over, int click);   /* the button (id) under the pointer / clicked */
int fe9_unitmenu_shown(void);
int fe9_unitmenu_window(void);                 /* a menu window of the game is there */
int fe9_unitmenu_moving(void);                 /* a unit chooses where to go */
void fe9_unitmenu_look(void);                  /* ... the cursor back on it */

/* game hooks (#if TARGET_PC in src/) */
int fe9_unit_move_tick(void* proc);            /* fn_80028FE4, every frame of choosing where to go; 1 = done here */
void* fe9_unit_switch(void);                   /* fn_800291D8: a unit to select next, or null */
void fe9_unit_menu_opened(void* menu);         /* fn_80073E34 */
void fe9_map_menu_opened(void* menu);          /* fn_80072900 */
int fe9_menu_quiet(void);                      /* fn_80024768: the choice was made by fe9_menu_auto */
int fe9_menu_auto(void* menu);                 /* fn_80024B6C: 1 choose the entry the cursor is on, 2 go back */
float fe9_menu_scale(const void* menu);        /* fn_80071F5C: of its size, 0 not shown */
void fe9_menu_unscale(const void* menu, float* x, float* y);   /* fn_80024DE4: the mouse, in the menu */
int fe9_menu_placed(const void* menu);         /* it stands beside a unit: no side of the picture */
const char* fe9_ctrlinfo_word(int button);     /* what a, b, x, y, z, start (0..5) do now by the game's corner panel; NULL: nothing, or no panel */
void fe9_prompt_text(const void* text, const void* node, const void* state);   /* fn_80007124: a text that is drawn */
int fe9_unit_target(int* x, int* y);           /* the target choice starts there */
void fe9_map_menu_end(void);                   /* the next map menu chooses End itself */
}
/* a button of the screen drawn now: registers its place, says whether it was clicked (hud.cpp) */
bool fe9_hud_zone(int id, float x0, float y0, float x1, float y1);
#endif
