/* fe9/codemod.h: code mods, <mod>/code.dll built from <mod>/code/ (codemod.cpp; what a mod sees
   is fe9mod.h) */
#ifndef FE9_CODEMOD_H
#define FE9_CODEMOD_H
/* host_main.cpp, before the game starts: loads code.dll of every mod that is on */
void fe9_codemods_load(void);
/* gameplay.cpp, once per frame on the game's thread */
extern "C" void fe9_codemods_frame(void);
#endif
