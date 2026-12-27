/* fe9/extras.h: Maniac and the Japanese disc, everything unlocked (extras.cpp; the mod menu's page
   "Extras"). The game's sources declare what they call themselves. */
#ifndef FE9_EXTRAS_H
#define FE9_EXTRAS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
int fe9_difficulties(void);             /* choices of the difficulty question: 3, with Maniac 4 */
void fe9_maniac_list(char* path);       /* zmap/<map>/dispos_m.bin -> Maniac's own enemy list */
void fe9_maniac_script(uint8_t* cmb);   /* a chapter script was loaded */
int fe9_unlocked(void);                 /* extras.unlock */
uint32_t fe9_clear_flags(uint32_t system);   /* the clear flags of the system data, or all of them */
void fe9_extras_frame(void);            /* game thread, every frame */
#ifdef __cplusplus
}
#include "fe9/gamemenu.h"
void fe9_rows_extras(GRows& r);
#endif
#endif
