/* encounter.cpp: hold A = faster, X = pause, during a fight or a staff */
#ifndef FE9_ENCOUNTER_H
#define FE9_ENCOUNTER_H
#include "fe9/gamemenu.h"

extern "C" {
void fe9_encounter_pad(void* status, int taken);   /* PADRead: controller 1; taken = a menu has it */
long long fe9_encounter_wait(void);                /* after a step's picture: waits while paused, returns its ticks */
int fe9_encounter_on(void);                        /* a fight or a staff the buttons work in */
int fe9_encounter_fight(void);                     /* ... also while a conversation or a movie in it runs */
void fe9_encounter_click(int pause);                /* the mouse: 0 faster until clicked again, 1 pause */
int fe9_encounter_fast(void);
int fe9_encounter_paused(void);
int fe9_encounter_keep(void);                      /* frame boundary: does the next frame start with this picture? */
float fe9_encounter_factor(void);                  /* clock factor A asks for, 1 = none */
}
void fe9_rows_encounter(GRows& r);
#endif
