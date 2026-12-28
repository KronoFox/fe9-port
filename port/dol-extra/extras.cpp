/* extras.cpp: extras.unlock = on (off): extras, gallery and trial maps without a cleared game or a
 * Game Boy Advance, fixed growth at New Game. It changes what the menus read, never the system data
 * in the save. */
#include "fe9/extras.h"
#include "fe9/mods.h"

extern "C" {

int fe9_unlocked(void) { return fe9_setting_bool("extras.unlock", 0); }
/* 1, 2, 4: cleared on Easy, Normal, Difficult; 8, 0x10, 0x20: linked with the three GBA games */
uint32_t fe9_clear_flags(uint32_t system) { return fe9_unlocked() ? system | 0x3F : system; }

}  // extern "C"
