/* fe9mod.h: everything a code mod needs (docs/port/MODDING.md). Build with build-mod.cmd.

     #include <fe9mod.h>

     FE9_HOOK(s32, fn_80012345, void *unit) {     // replaces the game's fn_80012345
         return fn_80012345_orig(unit) + 1;       // the original (or the next mod's hook)
     }

   Game functions and data are used by their decomp names: declare them (extern) and call them.
   Game memory holds 32-bit pointers in native byte order: PTR32(T) is such a field, and `char`
   is unsigned, as in the game's own sources. */
#ifndef FE9MOD_H
#define FE9MOD_H

#include <stddef.h>
#include <stdint.h>

#ifndef _DOLPHIN_TYPES_H_
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;
typedef float f32;
typedef double f64;
#endif

/* a pointer as the game stores it: struct { PTR32(char) name; }, *(PTR32(u8) *)(unit + 0x10) */
#define PTR32(T) T *__ptr32 __uptr
/* the value at a byte offset: FE9_AT(u8, unit, 0x1A) = 5 */
#define FE9_AT(T, p, off) (*(T *)((u8 *)(p) + (off)))

#ifdef __cplusplus
#define FE9_C extern "C"
extern "C" {
#else
#define FE9_C
#endif

/* replaces a game function; *orig then calls what was there before. Use FE9_HOOK. */
void fe9_mod_hook(const char *name, void *replacement, void **orig);
/* a function of the mod as the 32-bit pointer that game tables and callbacks hold */
u32 fe9_mod_callback(void *fn);
/* the function behind such a pointer */
void *fe9_mod_function(u32 pointer);
/* runs once per frame, on the game's thread */
void fe9_mod_on_frame(void (*fn)(void));
/* a line in fe9.log */
void fe9_mod_log(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* "key = value" of the mod's mod.ini */
const char *fe9_mod_setting(const char *key, const char *otherwise);
int fe9_mod_setting_int(const char *key, int otherwise);
/* the mod's folder, for files of its own */
const char *fe9_mod_dir(void);

#ifdef __cplusplus
}
#endif

#define FE9_HOOK(ret, name, ...)                                                                   \
    static ret (*name##_orig)(__VA_ARGS__);                                                        \
    static ret name##_hook(__VA_ARGS__);                                                           \
    __attribute__((constructor)) static void name##_install(void) {                                \
        fe9_mod_hook(#name, (void *)name##_hook, (void **)&name##_orig);                           \
    }                                                                                              \
    static ret name##_hook(__VA_ARGS__)

#endif
