/* padlayout.cpp: the controller help in the map corner (E_CtrlInfo, fn_8018DE24) laid out like the
 * controller whose buttons the button-icons mod shows. The places come with the mod:
 * <mod>/<style>/ctrlinfo.tsv, made from tools/mods/button_icons/layouts.tsv (columns: there).
 * Without the file, or with the mod off, the game keeps its GameCube places. */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "fe9/gamemenu.h"

namespace {
struct Item { float x, y, w, h, lx, ly; int align; };   /* align: -1 left, 0 center, 1 right */
struct Layout { bool ok; float w, h; Item item[6]; };
/* the game's order: A, B, X, Y, Z, Start (window/ctrlinfo images 2..7) */
const char* const kItem[6] = {"south", "east", "west", "north", "rb", "start"};
/* window/ctrlinfo images 8..22, the words: first and last drawn column of each */
const unsigned char kWord[15][2] = {{0, 35}, {2, 35}, {0, 40}, {0, 70}, {0, 70}, {0, 37}, {0, 46}, {0, 69},
                                    {0, 46}, {0, 85}, {0, 40}, {0, 34}, {0, 26}, {0, 45}, {0, 30}};

Layout load(const std::string& path) {
    Layout l{};
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return l;
    unsigned have = 0;
    for (char line[256]; fgets(line, sizeof line, f);) {
        char name[32], align[16] = "";
        float v[6] = {};
        if (line[0] == '#') continue;
        const int n = sscanf(line, "%31s %f %f %f %f %f %f %15s", name, v, v + 1, v + 2, v + 3, v + 4, v + 5, align);
        if (n >= 3 && !strcmp(name, "panel")) l.w = v[0], l.h = v[1], have |= 64;
        for (int i = 0; i < 6; i++)
            if (n == 8 && !strcmp(name, kItem[i])) {
                l.item[i] = {v[0], v[1], v[2], v[3], v[4], v[5], align[0] == 'l' ? -1 : align[0] == 'r'};
                have |= 1u << i;
            }
    }
    fclose(f);
    l.ok = have == 127;
    if (!l.ok) fprintf(stderr, "fe9-pad: %s: not a whole layout, GameCube places stay\n", path.c_str());
    return l;
}
const Layout& layout() {
    static Layout l;
    static std::string dir;
    std::string now = fe9_mods_variant_dir("button-icons");
    if (now != dir) dir = now, l = now.empty() ? Layout{} : load(now + "/ctrlinfo.tsv");
    return l;
}
}  // namespace

/* where a picture goes: q = x, y, w, h from the console's own top left corner of the panel (which
   keeps its bottom right corner on the screen). image: 0 the panel, 2..7 a button, 8..22 the word of
   button (w, h stay the picture's own). 0 = the console's places */
extern "C" int fe9_ctrlinfo_place(int image, int button, float* q) {
    const Layout& l = layout();
    if (!l.ok) return 0;
    const float ox = 176 - l.w, oy = 112 - l.h;
    if (image == 0) {
        q[0] = ox, q[1] = oy, q[2] = l.w, q[3] = l.h;
    } else if (image < 8) {
        const Item& i = l.item[image - 2];
        q[0] = ox + i.x - i.w / 2, q[1] = oy + i.y - i.h / 2, q[2] = i.w, q[3] = i.h;
    } else {
        const Item& i = l.item[button];
        const unsigned char* c = kWord[image - 8];
        q[0] = ox + i.lx - (i.align < 0 ? c[0] : i.align > 0 ? c[1] : (c[0] + c[1]) / 2.f);
        q[1] = oy + i.ly - 7;   /* a line of these words is 14 high */
    }
    return 1;
}
