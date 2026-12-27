/* fe9/cursor.h: the mouse pointer over the game (port/dol-extra/cursor.cpp). C++ */
#ifndef FE9_CURSOR_H
#define FE9_CURSOR_H

#include <memory>

struct Fe9Img;       /* fe9/gamemenu.h */
struct SDL_Window;

/* main thread (input.cpp). byKey: keyboard or mouse lead, not a controller; pointer: the mouse did it last */
void fe9_cursor_tick(SDL_Window* w, bool byKey, bool pointer, bool movie);
void fe9_cursor_moved(void);
/* game thread (gamemenu.cpp): the gauntlet of the menus as loaded; hd: from a texture pack */
void fe9_cursor_art(std::shared_ptr<const Fe9Img> img, bool hd);

#endif
