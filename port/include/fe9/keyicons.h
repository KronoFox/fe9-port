/* fe9/keyicons.h: pictures of keys, mouse buttons and controller buttons (port/dol-extra/keyicons.cpp).
   Game thread. C++ */
#ifndef FE9_KEYICONS_H
#define FE9_KEYICONS_H

#include <memory>
#include <string>

struct Fe9Img;

/* every frame: the game's icon sheet (window/icon.tpl) shows the keys now bound, while the button
   icons are set to Keyboard */
void fe9_keyicons_frame(void);
bool fe9_keyicons_shown(void);                               /* ... they are */
std::shared_ptr<const Fe9Img> fe9_keyicons_sheet(void);      /* that sheet, four times the size; else null */

/* a picture `px` pixels high; null without one (the button-icons mod is not built) */
std::shared_ptr<const Fe9Img> fe9_key_picture(const std::string& input, int px, bool wide);   /* as fe9_input_prompt names it */
std::shared_ptr<const Fe9Img> fe9_pad_picture(const std::string& role, int px);               /* as fe9_input_prompt_pad does */

#endif
