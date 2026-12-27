/* fe9/datamod.h: text patches of the game's data, the .ini files in <mod>/data (datamod.cpp, docs/port/MODDING.md),
   and the list of mods every part of the mod layer works from. */
#ifndef FE9_DATAMOD_H
#define FE9_DATAMOD_H
#include <stdint.h>

#include <functional>
#include <string>
#include <vector>

struct Fe9Mod {
    std::string id;    /* folder name */
    std::string dir;   /* full path, no trailing slash */
    int priority = 0;  /* mod.ini "priority": a higher one is applied later and wins */
};
/* the mods that are on, in the order they apply (priority, then name); empty with FE9_MODS=off */
std::vector<Fe9Mod> fe9_mods_enabled(void);
std::string fe9_mods_root(void);

typedef std::function<bool(const std::string& path, std::vector<uint8_t>& out)> Fe9ReadFile;
typedef std::function<void(const std::string& path, std::vector<uint8_t>&& bytes)> Fe9WriteFile;
/* applies the data/ files of the mods to FE8Data.bin and the .m files of Mess/: `read` gives a disc file with the
   file replacements already in it, `write` puts the patched one in its place. `messages`: the
   .m files of the disc */
void fe9_datamods_apply(const std::vector<Fe9Mod>& mods, const std::vector<std::string>& messages,
                        const Fe9ReadFile& read, const Fe9WriteFile& write);

/* what a mod asked for and did not get: "<mod>/data/items.ini:12: no item is called ..." */
void fe9_mods_problem(const std::string& text);
const std::vector<std::string>& fe9_mods_problems(void);

/* a new mod folder with every character, class and item of the game written out, all lines
   commented; returns its path, "" on failure (`error` says why) */
std::string fe9_mods_create(const std::string& name, const Fe9ReadFile& read, std::string* error);

/* dvd_dol.cpp: a file of the disc as it is without the mods; the Japanese disc (disc.japan) */
bool fe9_dvd_read_original(const std::string& path, std::vector<uint8_t>& out);
bool fe9_dvd_open_japan(const std::string& path, std::string* error);
extern "C" int fe9_dvd_japan(void);

#endif
