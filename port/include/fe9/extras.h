/* fe9/extras.h: everything unlocked (extras.cpp). The game's sources declare what they call themselves. */
#ifndef FE9_EXTRAS_H
#define FE9_EXTRAS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
int fe9_unlocked(void);                 /* extras.unlock */
uint32_t fe9_clear_flags(uint32_t system);   /* the clear flags of the system data, or all of them */
#ifdef __cplusplus
}
#endif
#endif
