/* stathelp.cpp: the game's help window (E_Help), smaller and with as many lines as its text has, and the
   status screen's help in numbers of the unit shown (docs/port/P7_APP.md "Help window").

     ui.help_size = 70    its size in percent, 50 to 100 (100: as on the console)

   The numbers come from what the game calculates itself: fn_801A8F80 (attack, hit, avoid, critical, dodge
   and attack speed of a battle unit), fn_801A8F14 (against the enemy's), fn_801A4BE0 (a second strike from
   4 attack speed more). Lines: \x01 switches between the colour of a term and plain text, \x02 is a space
   that does not end a line.
   Game thread. */
#include "fe9/endian.h"
#include "fe9/host.h"
#include "fe9/mods.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

extern "C" {
extern uint8_t lbl_80330EAC[];   /* battle: the unit shown, a copy with what is calculated from +0x284 on */
extern uint8_t lbl_80367218[];   /* no weapon */
const char* fn_8000E0E4(const void* id);                                    /* a message */
int fn_80010B78(const void* text, int font, float scale);                   /* its width */
void fn_8001003C(int16_t x, int16_t y, uint8_t col, uint8_t mode, uint8_t flags, float scale, float angle, const char* fmt, ...);
uint32_t fn_8000D354(const void* id);                                       /* there is such a message */
signed char fn_8003B258(void* unit);   /* Str */
signed char fn_8003AFA0(void* unit);   /* Mag */
signed char fn_8003AF28(void* unit);   /* Skill */
signed char fn_8003AEB0(void* unit);   /* Sp */
signed char fn_8003ACF8(void* unit);   /* Lck */
signed char fn_8003AA40(void* unit);   /* Def */
signed char fn_8003A778(void* unit);   /* Res */
signed char fn_8003A1E0(void* unit);   /* Wt */
signed char fn_8003A5B4(void* unit);   /* Build */
signed char fn_8003A398(void* unit);   /* Mv */
uint8_t fn_800386B0(void* unit);       /* Ex, 0xFF without */
uint8_t fn_8001D37C(const void* item);   /* a weapon's weight, might, hit, critical: forged ones too */
uint8_t fn_8001D500(const void* item);
uint8_t fn_8001D47C(const void* item);
uint8_t fn_8001D3FC(const void* item);
uint8_t fn_8001DDBC(const void* data);   /* its longest range */
int fn_8001DDC4(uint8_t kind);           /* magic */
uint64_t* fn_8001CB64(const void* item); /* 0x80 turns the weapon triangle around, 0x1000 its might alone */
float fn_80037904(void* unit, int day);  /* biorhythm: today's value, what it does (+2 hit, +3 avoid) */
void fn_80165E90(uint8_t* out, void* skills, float bio);
void fn_801A8CB8(void* unit, void* info);   /* support bonuses, from +4: attack, defense, hit, avoid, critical, dodge */
}

namespace {
struct Part { std::string s; bool label; int x; };
struct Line { std::vector<Part> p; int w = 0; };
std::vector<Line> gLines;
uint8_t* gUnit;   /* the status screen's */

int widthOf(std::string s) {
    std::replace(s.begin(), s.end(), '\x02', ' ');
    return s.empty() ? 0 : fn_80010B78(s.c_str(), -1, 1.0f);
}
int16_t s16(const uint8_t* p) { int16_t v; memcpy(&v, p, 2); return v; }
const uint8_t* ptr(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v ? (const uint8_t*)fe9_p32(v) : nullptr; }
/* the name of a class or an item: message id at +4 */
std::string nameOf(const uint8_t* rec) {
    const uint8_t* id = rec ? ptr(rec + 4) : nullptr;
    const char* t = id && fn_8000D354(id) ? fn_8000E0E4(id) : nullptr;
    return t ? t : "";
}
std::string num(int v) { return std::to_string(v); }
std::string plus(int v) { return (v < 0 ? "-" : "+") + num(std::abs(v)); }
std::string L(const char* s) { return std::string("\x01") + s + "\x01"; }

struct Term { std::string name; int v; bool always; int times = 1, over = 1; };
/* " = Skill 9 x 2 + Lck 7 - biorhythm 5"; what is missing from the total is named "other" */
std::string sum(int total, std::initializer_list<Term> terms) {
    std::string t;
    int left = total;
    auto add = [&](const std::string& n, int v, const std::string& tail) {
        std::string term = n + " " + num(std::abs(v)) + tail;
        std::replace(term.begin(), term.end(), ' ', '\x02');
        t += (t.empty() ? (v < 0 ? " = -\x02" : " = ") : v < 0 ? " -\x02" : " +\x02") + term;
    };
    for (const Term& m : terms) {
        left -= m.v * m.times / m.over;
        if (m.v || m.always) add(m.name, m.v, m.times > 1 ? " x " + num(m.times) : m.over > 1 ? " / " + num(m.over) : "");
    }
    if (left) add("other", left, "");
    return t;
}

const char* const kKinds[][2] = {{"axes", "lances"}, {"swords", "axes"}, {"lances", "swords"}, {}, {"wind", "thunder"}, {"fire", "wind"}, {"thunder", "fire"}};

std::string statText(const char* id) {
    uint8_t* const u = gUnit;
    if (strncmp(id, "MH_", 3)) return "";
    const std::string k = id + 3;
    const uint8_t* cls = ptr(u + 0x18C);
    const int str = fn_8003B258(u), mag = fn_8003AFA0(u), skl = fn_8003AF28(u), spd = fn_8003AEB0(u), lck = fn_8003ACF8(u);
    auto most = [&](int off) { return "\n" + L("Max") + " " + num((int8_t)cls[off]) + " as " + nameOf(cls); };

    /* what the page itself shows */
    const uint8_t* const b = lbl_80330EAC;
    const bool known = b[0x198] == u[0x198] && ptr(b + 0x188) == ptr(u + 0x188);
    const uint8_t* const slot = known && (int8_t)b[0x2C8] > 0 ? b + 0x284 : lbl_80367218;
    const uint8_t* const w = ptr(slot);
    const uint8_t* const held = known ? ptr(b + 0x28C) : nullptr;
    const uint64_t flags = w ? *fn_8001CB64(slot) : 0;
    const int wt = held ? fn_8001D37C(b + 0x28C) : 0, slow = std::max(0, wt - str), as = std::max(0, spd - slow);
    const int kind = w ? w[0x13] : 0xC;
    const bool magic = w && fn_8001DDC4((uint8_t)kind);
    const std::string wn = nameOf(w), hn = nameOf(held);
    int8_t bio[5] = {}, sup[12] = {};
    fn_80165E90((uint8_t*)bio, u + 0x1BC, fn_80037904(u, -1));
    fn_801A8CB8(u, sup);
    const int8_t* const s = sup + 4;
    auto triangle = [&](int v) {
        if (kind > 6 || kind == 3 || !w) return std::string();
        const bool turned = flags & 0x80;
        return "\n" + L("Triangle") + " +" + num(v) + " against " + kKinds[kind][turned] + ", -" + num(v) + " against " + kKinds[kind][!turned];
    };

    if (k == "STR") {
        std::string t = L("Atk") + " " + plus(str) + " with swords, lances, axes and bows\n" + L("Carries") + " up to Wt " + num(str) + " at full speed";
        if (held && slow) t += "\n" + hn + " weighs " + num(wt) + ": attack speed -" + num(slow);
        return t + most(0x4D);
    }
    if (k == "MPOW") return L("Atk") + " " + plus(mag) + " with magic" + most(0x4E);
    if (k == "TECH") return L("Hit") + " " + plus(2 * skl) + " (2 per point)\n" + L("Crit") + " " + plus(skl / 2) + " (1 per 2 points)" + most(0x4F);
    if (k == "QUICK") {
        std::string t = L("Attack speed") + " " + num(as) + sum(as, {{"Sp", spd, true}});
        if (slow) t = L("Attack speed") + " " + num(as) + " = Sp " + num(spd) + " - " + num(slow) + " (" + hn + " weighs " + num(wt) + ", Str " + num(str) + ")";
        t += "\n" + L("Strikes twice") + (as >= 4 ? " against attack speed " + num(as - 4) + (as > 4 ? " or less" : "") : std::string(" from attack speed 4 on"));
        t += "\n" + L("Struck twice") + " by attack speed " + num(as + 4) + " or more" + "\n" + L("Avo") + " " + plus(2 * as) + " (2 per point)";
        return t + most(0x50);
    }
    if (k == "LUCK") return L("Hit") + " " + plus(lck) + "  " + L("Avo") + " " + plus(lck) + "  " + L("Ddg") + " " + plus(lck) + " (1 per point)\n" + L("Max") + " 40";
    if (k == "DEF" || k == "MDEF") {
        const bool res = k == "MDEF";
        const int own = res ? fn_8003A778(u) : fn_8003AA40(u), land = known ? (int8_t)b[res ? 0x2B5 : 0x2B4] : 0, all = own + land + s[1];
        std::string t = L(res ? "Magic damage taken" : "Damage taken") + " = enemy Atk - " + num(all);
        if (all != own) t += "\n" + num(all) + sum(all, {{res ? "Res" : "Def", own, true}, {"terrain", land, false}, {"support", s[1], false}});
        return t + most(res ? 0x53 : 0x52);
    }
    if (k == "ATK" && w) {
        const int atk = s16(b + 0x298);
        std::string t = L("Atk") + " " + num(atk);
        if (flags & 0x1000) t += sum(atk, {{wn, fn_8001D500(slot), true}, {"support", s[0], false}});
        else t += sum(atk, {{magic ? "Mag" : "Str", magic ? mag : str, true}, {wn, fn_8001D500(slot), true}, {"support", s[0], false}});
        return t + "\n" + L("Damage") + " = Atk - enemy " + (magic ? "Res" : "Def") + triangle(1);
    }
    if (k == "HIT" && w) {
        const int hit = s16(b + 0x29E);
        return L("Hit") + " " + num(hit) + sum(hit, {{wn, fn_8001D47C(slot), true}, {"Skill", skl, true, 2}, {"Lck", lck, true}, {"biorhythm", bio[2], false}, {"support", s[2], false}}) +
               "\n" + L("Chance") + " = Hit - enemy Avo" + triangle(10);
    }
    if (k == "AVO" && known) {
        const int avo = s16(b + 0x2A0);
        return L("Avo") + " " + num(avo) + sum(avo, {{"attack speed", as, true, 2}, {"Lck", lck, true}, {"terrain", (int8_t)b[0x2B6], false}, {"biorhythm", bio[3], false}, {"support", s[3], false}}) +
               "\n" + L("Enemy's chance") + " = their Hit - " + num(avo);
    }
    if (k == "CRIT" && w) {
        const int crit = s16(b + 0x2A4);
        return L("Crit") + " " + num(crit) + sum(crit, {{wn, fn_8001D3FC(slot), true}, {"Skill", skl, true, 1, 2}, {"support", s[4], false}}) +
               "\n" + L("Chance") + " = Crit - enemy Ddg\n" + L("Damage") + " x 3";
    }
    if (k == "CRIAVO" && known) {
        const int ddg = s16(b + 0x2A6);
        return L("Ddg") + " " + num(ddg) + sum(ddg, {{"Lck", lck, true}, {"support", s[5], false}}) + "\n" + L("Enemy's critical chance") + " = their Crit - " + num(ddg);
    }
    if (k == "RNG" && w) {
        const int lo = w[0x1D], hi = fn_8001DDBC(w);
        if (hi > 20) return "";
        return L("Reaches") + " " + (lo == hi ? num(hi) : num(lo) + " to " + num(hi)) + (hi == 1 ? " square" : " squares") + "\nAttacks from other distances go unanswered";
    }
    if (k == "WEIGHT") {
        const int me = fn_8003A1E0(u);
        return L("Shoves") + " units up to Wt " + num(me + 2) + "\n" + L("Rescues") + " units up to Wt " + num(me - 2) + "\n" + L("Can be rescued") + " by units from Wt " + num(me + 2);
    }
    if (k == "IDO") return L("Moves") + " " + num(fn_8003A398(u)) + (fn_8003A398(u) == 1 ? " square" : " squares") + " on open ground";
    if (k == "EX") {
        const int ex = fn_800386B0(u), lv = (int8_t)u[0x19A];
        if (ex >= 100 || lv >= 20) return "";
        return L(("Level " + num(lv + 1)).c_str()) + " in " + num(100 - ex) + " more";
    }
    if (k == "BIO")
        return L("Now") + " Hit " + plus(bio[2]) + ", Avo " + plus(bio[3]) + "\nIt turns a little every turn: 5 more at its\nhighest, 5 less at its lowest";
    if (k == "BUILD") {
        const int build = fn_8003A5B4(u), me = fn_8003A1E0(u);
        return L("Wt") + " " + num(me) + sum(me, {{"Build", build, true}, {"armor and mount", me - build, false}}) + "\n" + L("Wt") + " decides who shoves and rescues whom";
    }
    if (k == "XTYPE") return "Weapons made against a type shown here\nhave twice their Mt";
    if (k == "SKILLCP") return L("Used") + " / " + L("room") + " for skills\nA new one has to fit into what is left";
    if (k == "WL") return "Uses weapons up to this level\nIt rises with use: E, D, C, B, A, S";
    if (k == "SUP") return "What partners within 3 squares add";
    if (k == "SUPC") return "Within 3 squares each partner adds the\nsupport bonuses shown here";
    return "";
}

/* one line of the text, wrapped where it gets too long */
void addLine(const std::string& t, int most) {
    Line l;
    bool label = false;
    size_t i = 0;
    std::string word, run;
    auto flushRun = [&] {
        if (run.empty()) return;
        std::replace(run.begin(), run.end(), '\x02', ' ');
        l.p.push_back({run, label, l.w});
        l.w += widthOf(run);
        run.clear();
    };
    for (; i <= t.size(); i++) {
        const char c = i < t.size() ? t[i] : '\0';
        if (c != ' ' && c != '\x01' && c) { word += c; continue; }
        if (!word.empty() && l.w + widthOf(run + word) > most && (l.w || !run.empty())) {
            flushRun();
            gLines.push_back(l);
            l = Line();
        }
        run += word, word.clear();
        if (c == ' ' && !(run.empty() && l.p.empty()) && !(run.empty() && label)) run += c;
        if (c != ' ') flushRun();
        if (c == '\x01') label = !label;
    }
    gLines.push_back(l);
}
}  // namespace

extern "C" {

float fe9_help_scale(void) {
    static const char* const env = getenv("FE9_HELP_SIZE");
    return std::clamp(env ? atoi(env) : fe9_setting_int("ui.help_size", 70), 50, 100) / 100.f;
}

/* fn_8007DAC4: the texts set until the call with null are the status screen's, about this unit */
void fe9_help_unit(void* unit) { gUnit = (uint8_t*)unit; }

/* fn_80167190: takes the text of the message id; its lines and the widest one's width */
int fe9_help_lines(const char* id, int* width) {
    gLines.clear();
    std::string t = gUnit && id ? statText(id) : "";
    if (t.empty()) t = id ? fn_8000E0E4(id) : "";
    for (size_t a = 0;;) {
        const size_t e = t.find('\n', a);
        addLine(t.substr(a, e == std::string::npos ? e : e - a), (int)(540 / fe9_help_scale()));
        if (e == std::string::npos) break;
        a = e + 1;
    }
    *width = 0;
    for (const Line& l : gLines) *width = std::max(*width, l.w);
    return (int)gLines.size();
}

/* fn_801676AC: in the window's own space, a line every 24 */
void fe9_help_draw(int x, int y) {
    for (const Line& l : gLines) {
        for (const Part& p : l.p)
            fn_8001003C((int16_t)(x + p.x), (int16_t)y, p.label ? 30 : 2, 0, 0, 1.0f, 0.0f, "%s", p.s.c_str());
        y += 24;
    }
}

}  // extern "C"
