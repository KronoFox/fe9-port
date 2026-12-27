/* datamod.cpp: text patches of characters, classes, items and messages (docs/port/MODDING.md).
 *
 *   <mod>/data/characters.ini   [Ike]          growths.str += 10
 *   <mod>/data/classes.ini      [Swordmaster]  move = 8
 *   <mod>/data/items.ini        [Iron Sword]   might = 7
 *   <mod>/data/text.ini                        MPID_IKE = Ike the Bold
 *
 * The files are applied to the disc's FE8Data.bin and Mess/<x>.m before the game reads them, field by
 * field and mod after mod, so mods that change different things work together. Both are
 * Intelligent Systems containers (docs/formats/fe8data.md): data, relocated pointers, labels. New
 * strings go to the end of the data; nothing moves, so every other label stays where it was.
 *
 * One table per record type (kCharacters, kClasses, kItems) drives reading a patch and writing the
 * commented sheets of a new mod (fe9_mods_create), so the two cannot disagree. */
#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#else
#include <iconv.h>
#endif

#include <algorithm>
#include <map>
#include <set>
#include <unordered_map>

#include "fe9/datamod.h"

extern "C" const char* fe9_user_dir(void);            /* app_mac.cpp */
extern "C" const char* fe9_setting(const char* key);  /* app_mac.cpp */

namespace {
typedef std::string S;
typedef std::vector<uint8_t> Bytes;

/* ---- text ---- */
#ifdef _WIN32
S recode(const S& s, UINT from, UINT to, bool* ok) {
    if (s.empty()) return s;
    int n = MultiByteToWideChar(from, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), NULL, 0);
    if (n <= 0) { if (ok) *ok = false; return s; }
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(from, 0, s.data(), (int)s.size(), &w[0], n);
    BOOL lost = FALSE;
    const bool sjis = to != CP_UTF8;
    int m = WideCharToMultiByte(to, sjis ? WC_NO_BEST_FIT_CHARS : 0, w.data(), n, NULL, 0, NULL, sjis ? &lost : NULL);
    S o((size_t)(m > 0 ? m : 0), '\0');
    if (m > 0) WideCharToMultiByte(to, sjis ? WC_NO_BEST_FIT_CHARS : 0, w.data(), n, &o[0], m, NULL, NULL);
    if (ok && (m <= 0 || lost)) *ok = false;
    return o;
}
S toUtf8(const S& s) { return recode(s, 932, CP_UTF8, nullptr); }
S toSjis(const S& s, bool* ok) { return recode(s, CP_UTF8, 932, ok); }
#else
S recode(const S& s, const char* from, const char* to, bool* ok) {
    iconv_t cd = iconv_open(to, from);
    if (cd == (iconv_t)-1) return s;
    S o(s.size() * 4 + 4, '\0');
    char *in = (char*)s.data(), *out = &o[0];
    size_t a = s.size(), b = o.size(), r = iconv(cd, &in, &a, &out, &b);
    iconv_close(cd);
    if (r == (size_t)-1) { if (ok) *ok = false; return s; }
    o.resize(o.size() - b);
    return o;
}
S toUtf8(const S& s) { return recode(s, "CP932", "UTF-8", nullptr); }
S toSjis(const S& s, bool* ok) { return recode(s, "UTF-8", "CP932", ok); }
#endif
S trim(const S& s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == S::npos ? "" : s.substr(a, b - a + 1);
}
S upper(S s) { for (char& c : s) c = (char)toupper((unsigned char)c); return s; }
S lower(S s) { for (char& c : s) c = (char)tolower((unsigned char)c); return s; }
bool startsWith(const S& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }
std::vector<S> split(const S& s, const char* seps) {
    std::vector<S> o;
    for (size_t p = 0; p <= s.size();) {
        size_t q = s.find_first_of(seps, p);
        S w = trim(s.substr(p, q == S::npos ? S::npos : q - p));
        if (!w.empty()) o.push_back(w);
        if (q == S::npos) break;
        p = q + 1;
    }
    return o;
}
/* a whole number ("-3"); false for anything else */
bool number(const S& s, double* v) {
    char* e = nullptr;
    *v = strtod(s.c_str(), &e);
    return e != s.c_str() && !*e && isfinite(*v);
}
S escape(const S& s) {
    S o;
    for (char c : s) o += c == '\n' ? S("\\n") : c == '\\' ? S("\\\\") : S(1, c);
    return o;
}
S unescape(const S& s) {
    S o;
    for (size_t i = 0; i < s.size(); i++)
        if (s[i] == '\\' && i + 1 < s.size()) { i++; o += s[i] == 'n' ? '\n' : s[i]; }
        else o += s[i];
    return o;
}

/* ---- the container ---- */
uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
void put32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
class Container {
public:
    bool changed = false;
    bool parse(const Bytes& f) {
        if (f.size() < 0x20 || be32(&f[0]) != f.size()) return false;
        const uint64_t ds = be32(&f[4]), np = be32(&f[8]), nl = (uint64_t)be32(&f[12]) + be32(&f[16]);
        const uint64_t lab = 0x20 + ds + 4 * np, names = lab + 8 * nl;
        if (names > f.size()) return false;
        nLabels1 = be32(&f[12]);
        data.assign(f.begin() + 0x20, f.begin() + 0x20 + ds);
        for (uint64_t i = 0; i < np; i++) ptrs.insert(be32(&f[0x20 + ds + 4 * i]));
        for (uint64_t i = 0; i < nl; i++) {
            uint32_t off = be32(&f[lab + 8 * i]);
            uint64_t no = names + be32(&f[lab + 8 * i + 4]);
            if (no >= f.size() || off > data.size()) return false;
            const uint8_t* e = (const uint8_t*)memchr(&f[no], 0, f.size() - no);
            if (!e) return false;
            labels.push_back({off, S((const char*)&f[no], (size_t)(e - &f[no]))});
            index[labels.back().second] = labels.size() - 1;
        }
        return true;
    }
    Bytes build() const {
        Bytes d = data;
        while (d.size() & 3) d.push_back(0);
        S names;
        std::vector<uint32_t> no;
        for (auto& l : labels) { no.push_back((uint32_t)names.size()); names += l.second; names += '\0'; }
        Bytes o(0x20);
        o.insert(o.end(), d.begin(), d.end());
        auto w = [&](uint32_t v) { uint8_t b[4]; put32(b, v); o.insert(o.end(), b, b + 4); };
        for (uint32_t p : ptrs) w(p);
        for (size_t i = 0; i < labels.size(); i++) { w(labels[i].first); w(no[i]); }
        o.insert(o.end(), names.begin(), names.end());
        put32(&o[0], (uint32_t)o.size());
        put32(&o[4], (uint32_t)d.size());
        put32(&o[8], (uint32_t)ptrs.size());
        put32(&o[12], nLabels1);
        put32(&o[16], (uint32_t)labels.size() - nLabels1);
        return o;
    }
    bool label(const S& n, uint32_t* off) const {
        auto it = index.find(n);
        if (it == index.end()) return false;
        *off = labels[it->second].first;
        return true;
    }
    S strAt(uint32_t o) const {
        if (o >= data.size()) return "";
        const uint8_t* e = (const uint8_t*)memchr(&data[o], 0, data.size() - o);
        return e ? S((const char*)&data[o], (size_t)(e - &data[o])) : "";
    }
    /* the string a pointer field names ("" = null) */
    S ptrStr(uint32_t o) const { return ptrs.count(o) ? strAt(be32(&data[o])) : ""; }
    uint32_t addStr(const S& s) {
        auto it = added.find(s);
        if (it != added.end()) return it->second;
        while (data.size() & 3) data.push_back(0);
        uint32_t o = (uint32_t)data.size();
        data.insert(data.end(), s.begin(), s.end());
        data.push_back(0);
        added[s] = o;
        changed = true;
        return o;
    }
    void setPtrStr(uint32_t o, const S& s) {
        if (s == ptrStr(o)) return;
        if (s.empty()) { ptrs.erase(o); put32(&data[o], 0); }
        else { uint32_t v = addStr(s); ptrs.insert(o); put32(&data[o], v); }
        changed = true;
    }
    void setLabelStr(const S& n, const S& s) {
        auto it = index.find(n);
        if (it != index.end()) {
            if (strAt(labels[it->second].first) == s) return;
            labels[it->second].first = addStr(s);
        } else {   /* new labels at the end of the first group */
            labels.insert(labels.begin() + nLabels1, {addStr(s), n});
            nLabels1++;
            index.clear();
            for (size_t i = 0; i < labels.size(); i++) index[labels[i].second] = i;
        }
        changed = true;
    }
    void set8(uint32_t o, uint8_t v) { if (data[o] != v) { data[o] = v; changed = true; } }
    Bytes data;
    std::vector<std::pair<uint32_t, S>> labels;
private:
    uint32_t nLabels1 = 0;
    std::set<uint32_t> ptrs;
    std::unordered_map<S, size_t> index;
    std::unordered_map<S, uint32_t> added;
};

/* ---- the fields ---- */
enum Kind : uint8_t {
    U8, S8, U16,    /* one number */
    STATS,          /* n numbers, names in kStats: "bases = ..." or "bases.str = ..." */
    RANGE,          /* two U8, "1-2" */
    MSG,            /* text of the message the pointer names */
    REF,            /* the record of another table (arg: its Table) */
    WORDS,          /* n pointers to words of a fixed list (arg: the list); empty ones null */
    ID,             /* a resource name with a fixed prefix (arg) */
    RANKS,          /* "sword D, lance C": one letter per weapon type */
    SKILLS,         /* n SID_ names */
};
struct Field { const char* key; Kind kind; uint16_t off; uint8_t n; bool sgn; const char* arg; };
const char* const kStats[] = {"hp", "str", "mag", "skl", "spd", "lck", "def", "res", "mov", "con"};
const char* const kRankTypes[] = {"sword", "lance", "axe", "bow", "fire", "thunder", "wind", "staff"};
const char kAffinity[] = "fire thunder wind water dark light heaven telius";
const char kWeapons[] = "sword lance axe bow flame thunder wind rod knife fang item acc";
const char kRankLetter[] = "S A B C D E N";
const char kTraits[] = "mage fly knight armor alize human beast dragon bird final hero boss doorbreak";
const char kItemTraits[] =
    "twice magsw revatr fang longfar poison sh crit0 sealcrit skysfxseal lycsfxseal lycdamhalf sfxseal finalonly "
    "blackonly heroonly humanonly beastonly knightonly shootonly eqA eqB eqC eqD eqrevA beastsamul JH movtw breath "
    "resire weakA stormsw flutter infinity valuable noneart absolutehit areaattack";

const Field kCharacters[] = {
    {"name", MSG, 0x04, 1, false, nullptr},      {"class", REF, 0x10, 1, false, "classes"},
    {"level", U8, 0x36, 1, false, nullptr},      {"affinity", WORDS, 0x14, 1, false, kAffinity},
    {"ranks", RANKS, 0x18, 1, false, nullptr},   {"skills", SKILLS, 0x1C, 3, false, nullptr},
    {"bases", STATS, 0x39, 8, true, nullptr},    {"growths", STATS, 0x41, 8, false, nullptr},
    {"con", S8, 0x37, 1, true, nullptr},         {"weight", S8, 0x38, 1, true, nullptr},
    {"face", ID, 0x0C, 1, false, "FID_"},        {"model", ID, 0x28, 1, false, "AID_"},
    {"model2", ID, 0x2C, 1, false, "AID_"},
};
const Field kClasses[] = {
    {"name", MSG, 0x04, 1, false, nullptr},      {"help", MSG, 0x08, 1, false, nullptr},
    {"promotes", REF, 0x0C, 1, false, "classes"}, {"ranks", RANKS, 0x14, 1, false, nullptr},
    {"skills", SKILLS, 0x18, 5, false, nullptr}, {"traits", WORDS, 0x2C, 3, false, kTraits},
    {"move", U8, 0x3E, 1, false, nullptr},       {"bases", STATS, 0x44, 8, true, nullptr},
    {"caps", STATS, 0x4C, 8, false, nullptr},    {"growths", STATS, 0x54, 8, false, nullptr},
    {"con", U8, 0x3C, 1, false, nullptr},        {"weight", U8, 0x3D, 1, false, nullptr},
    {"capacity", U8, 0x40, 1, false, nullptr},   {"weapon", REF, 0x10, 1, false, "items"},
    {"model", ID, 0x38, 1, false, "AID_"},
};
const Field kItems[] = {
    {"name", MSG, 0x04, 1, false, nullptr},      {"help", MSG, 0x08, 1, false, nullptr},
    {"might", U8, 0x43, 1, false, nullptr},      {"hit", U8, 0x44, 1, false, nullptr},
    {"crit", U8, 0x46, 1, false, nullptr},       {"weight", U8, 0x45, 1, false, nullptr},
    {"range", RANGE, 0x47, 2, false, nullptr},   {"uses", U8, 0x42, 1, false, nullptr},
    {"price", U16, 0x40, 1, false, nullptr},     {"rank", WORDS, 0x14, 1, false, kRankLetter},
    {"type", WORDS, 0x0C, 1, false, kWeapons},   {"type2", WORDS, 0x10, 1, false, kWeapons},
    {"traits", WORDS, 0x18, 6, false, kItemTraits}, {"effective", WORDS, 0x30, 2, false, kTraits},
    {"bonuses", STATS, 0x4B, 10, true, nullptr}, {"exp", U8, 0x4A, 1, false, nullptr},
    {"icon", U8, 0x49, 1, false, nullptr},
};
struct Table {
    const char *file, *one, *label, *prefix;
    uint32_t size;
    const Field* f;
    int nf;
};
const Table kTables[] = {
    {"characters", "character", "PersonData", "PID_", 0x54, kCharacters, sizeof kCharacters / sizeof *kCharacters},
    {"classes", "class", "JobData", "JID_", 0x64, kClasses, sizeof kClasses / sizeof *kClasses},
    {"items", "item", "ItemData", "IID_", 0x60, kItems, sizeof kItems / sizeof *kItems},
};
const Table* tableOf(const S& file) {
    for (auto& t : kTables)
        if (file == t.file) return &t;
    return nullptr;
}

std::vector<S> gProblems;

/* ---- the database: FE8Data.bin with the messages ---- */
struct Db {
    Container fe8;
    std::map<S, Container> mess;   /* "Mess/common.m" -> container */
    S where;                       /* "<mod>/data/items.ini:12" */
    S lastProblem;
    void problem(const S& t) {   /* once, not for every record of the same name */
        const S line = where + ": " + t;
        if (line != lastProblem) fe9_mods_problem(line);
        lastProblem = line;
    }

    Container* common() { auto it = mess.find("Mess/common.m"); return it == mess.end() ? nullptr : &it->second; }
    S message(const S& label) {
        Container* c = common();
        uint32_t o;
        return c && !label.empty() && c->label(label, &o) ? toUtf8(c->strAt(o)) : "";
    }
    uint32_t count(const Table& t) { uint32_t o; return fe8.label(t.label, &o) && o + 4 <= fe8.data.size() ? be32(&fe8.data[o]) : 0; }
    uint32_t rec(const Table& t, uint32_t i) { uint32_t o = 0; fe8.label(t.label, &o); return o + 4 + i * t.size; }
    S id(const Table& t, uint32_t i) { return toUtf8(fe8.ptrStr(rec(t, i))); }
    S name(const Table& t, uint32_t i) { return message(fe8.ptrStr(rec(t, i) + 4)); }

    /* records a name stands for: its ID (with or without the prefix), else its name in the game */
    std::vector<uint32_t> find(const Table& t, const S& want) {
        std::vector<uint32_t> r;
        const uint32_t n = count(t);
        const S w = upper(want), wp = upper(t.prefix) + w;
        if (want == "*") {
            for (uint32_t i = 0; i < n; i++) r.push_back(i);
            return r;
        }
        for (uint32_t i = 0; i < n; i++) {
            S x = upper(id(t, i));
            if (x == w || x == wp) r.push_back(i);
        }
        if (!r.empty()) return r;
        for (uint32_t i = 0; i < n; i++)
            if (upper(name(t, i)) == w) r.push_back(i);
        return r;
    }
    /* the closest existing name, for a problem line */
    S nearest(const Table& t, const S& want) {
        std::vector<S> all;
        for (uint32_t i = 0; i < count(t); i++) {
            all.push_back(name(t, i));
            all.push_back(id(t, i).substr(strlen(t.prefix)));
        }
        return nearestOf(all, want);
    }
    static S nearestOf(const std::vector<S>& all, const S& want) {
        const S w = upper(want);
        size_t best = w.size() / 2 + 1;
        S r;
        for (const S& a : all) {
            if (a.empty()) continue;
            const S b = upper(a);
            std::vector<size_t> d(b.size() + 1);
            for (size_t j = 0; j <= b.size(); j++) d[j] = j;
            for (size_t i = 1; i <= w.size(); i++) {
                size_t prev = d[0]++;
                for (size_t j = 1; j <= b.size(); j++) {
                    size_t cur = d[j];
                    d[j] = std::min({d[j] + 1, d[j - 1] + 1, prev + (w[i - 1] != b[j - 1])});
                    prev = cur;
                }
            }
            if (d[b.size()] < best) best = d[b.size()], r = a;
        }
        return r;
    }
    static S hint(const S& near_) { return near_.empty() ? "" : " (did you mean " + near_ + "?)"; }

    std::vector<S> skillIds() {
        std::vector<S> r;
        uint32_t o;
        if (!fe8.label("SkillData", &o)) return r;
        const uint32_t n = be32(&fe8.data[o]);
        for (uint32_t i = 0; i < n && o + 4 + (i + 1) * 0x28 <= fe8.data.size(); i++) r.push_back(fe8.ptrStr(o + 4 + i * 0x28));
        return r;
    }
    /* "" for the few that the American disc left untranslated */
    S skillName(const S& sid) {
        const S n = message("M" + sid);
        return std::any_of(n.begin(), n.end(), [](char c) { return (unsigned char)c >= 0x80; }) ? "" : n;
    }

    /* ---- one value ---- */
    int get(uint32_t o, bool sgn) { return sgn ? (int8_t)fe8.data[o] : fe8.data[o]; }
    void setNum(uint32_t o, Kind k, bool sgn, char op, double v, const S& key) {
        const int old = k == U16 ? fe8.data[o] << 8 | fe8.data[o + 1] : get(o, sgn);
        double x = op == '+' ? old + v : op == '-' ? old - v : op == '*' ? old * v : v;
        const int lo = sgn ? -128 : 0, hi = k == U16 ? 65535 : sgn ? 127 : 255;
        int i = (int)lround(x);
        if (i < lo || i > hi) {
            if (!op) problem(key + ": " + std::to_string(i) + " is outside " + std::to_string(lo) + " to " + std::to_string(hi));
            i = i < lo ? lo : hi;
        }
        if (k == U16) fe8.set8(o, (uint8_t)(i >> 8)), fe8.set8(o + 1, (uint8_t)i);
        else fe8.set8(o, (uint8_t)i);
    }
    void setMessage(const Table& t, const Field& f, const std::vector<uint32_t>& recs, const S& value) {
        Container* c = common();
        if (!c) return;
        bool ok = true;
        const S text = toSjis(unescape(value), &ok);
        if (!ok) problem(S(f.key) + ": the game's font has no such letter in \"" + value + "\"");
        for (uint32_t i : recs) {
            const uint32_t o = rec(t, i) + f.off;
            S label = fe8.ptrStr(o);
            /* a label other records use too (112 characters are a "Soldier") stays; these get their own */
            bool shared = label.empty();
            for (uint32_t j = 0; !shared && j < count(t); j++)
                shared = fe8.ptrStr(rec(t, j) + f.off) == label && !std::binary_search(recs.begin(), recs.end(), j);
            if (shared) {
                label = S(f.off == 4 ? "MMOD_" : "MHMOD_") + fe8.ptrStr(rec(t, i));
                fe8.setPtrStr(o, label);
            }
            c->setLabelStr(label, text);
        }
    }
    bool word(const char* list, const S& w, S* out) {
        for (const S& x : split(list, " "))
            if (upper(x) == upper(w)) { *out = x; return true; }
        return false;
    }
    /* a word of a WORDS or SKILLS list as the game writes it; "" (and a problem) if there is none */
    S listed(const Field& f, const S& key, S x) {
        S hit;
        if (f.kind == WORDS) {
            if (lower(x) == "staff") x = "rod";
            if (lower(x) == "fire" && f.arg == kWeapons) x = "flame";
            if (!word(f.arg, x, &hit)) problem(key + ": \"" + x + "\" is none of: " + f.arg);
            return hit;
        }
        const S u = upper(x);
        const std::vector<S> sids = skillIds();
        for (const S& s : sids)
            if (s == u || s == "SID_" + u) hit = s;
        for (const S& s : sids)
            if (hit.empty() && upper(skillName(s)) == u) hit = s;
        if (hit.empty()) {
            std::vector<S> all;
            for (const S& s : sids) { all.push_back(skillName(s)); all.push_back(s.substr(4)); }
            problem("no skill is called \"" + x + "\"" + hint(nearestOf(all, x)));
        }
        return hit;
    }
    /* skills += Adept, traits -= human */
    void setList(const Table& t, const std::vector<uint32_t>& recs, const Field& f, const S& key, bool add, const S& value) {
        std::vector<S> words;
        for (const S& x : split(value, f.kind == WORDS ? " \t," : ",")) {
            words.push_back(listed(f, key, x));
            if (words.back().empty()) return;
        }
        for (uint32_t i : recs) {
            std::vector<S> has;
            for (int s = 0; s < f.n; s++)
                if (S v = fe8.ptrStr(rec(t, i) + f.off + 4 * (uint32_t)s); !v.empty()) has.push_back(v);
            for (const S& w : words) {
                auto at = std::find(has.begin(), has.end(), w);
                if (add && at == has.end()) has.push_back(w);
                if (!add && at != has.end()) has.erase(at);
            }
            if (has.size() > f.n) { problem(S(t.one) + " " + show(t, i, t.f[0]) + ": " + key + ": at most " + std::to_string(f.n)); continue; }
            for (int s = 0; s < f.n; s++) fe8.setPtrStr(rec(t, i) + f.off + 4 * (uint32_t)s, (size_t)s < has.size() ? has[(size_t)s] : "");
        }
    }
    void set(const Table& t, std::vector<uint32_t> recs, const S& key, char op, const S& value) {
        const S k = lower(key), base = k.substr(0, k.find('.')), sub = k.find('.') == S::npos ? "" : k.substr(k.find('.') + 1);
        const Field* f = nullptr;
        for (int i = 0; i < t.nf; i++)
            if (base == t.f[i].key) f = &t.f[i];
        double v = 0;
        if (base == "raw") {   /* raw.5C = 3: the byte at that offset (docs/formats/fe8data.md) */
            char* e = nullptr;
            const unsigned long o = strtoul(sub.c_str(), &e, 16);
            if (sub.empty() || *e || o >= t.size) return problem(key + ": no such byte in a " + t.one);
            if (!number(value, &v)) return problem(key + ": \"" + value + "\" is no number");
            for (uint32_t i : recs) setNum(rec(t, i) + (uint32_t)o, U8, false, op, v, key);
            return;
        }
        if (!f) {
            std::vector<S> all;
            for (int i = 0; i < t.nf; i++) all.push_back(t.f[i].key);
            return problem(S("a ") + t.one + " has no \"" + key + "\"" + hint(nearestOf(all, base)));
        }
        const bool numeric = f->kind == U8 || f->kind == S8 || f->kind == U16 || f->kind == STATS || f->kind == RANGE;
        if (op && op != '*' && sub.empty() && (f->kind == WORDS || f->kind == SKILLS)) return setList(t, recs, *f, key, op == '+', value);
        if (op && !numeric) return problem(key + ": cannot be changed with " + op + "=");
        if (!sub.empty() && f->kind != STATS && f->kind != RANKS) return problem("\"" + key + "\" has no parts");
        if (!op && sub.empty())   /* nothing to do for those that have the value already */
            recs.erase(std::remove_if(recs.begin(), recs.end(), [&](uint32_t i) { return trim(show(t, i, *f)) == value; }), recs.end());
        if (recs.empty()) return;
        switch (f->kind) {
        case U8: case S8: case U16:
            if (!number(value, &v)) return problem(key + ": \"" + value + "\" is no number");
            for (uint32_t i : recs) setNum(rec(t, i) + f->off, f->kind, f->sgn, op, v, key);
            return;
        case STATS: {
            if (!sub.empty()) {
                int s = 0;
                while (s < f->n && sub != kStats[s]) s++;
                if (s == f->n) return problem("no stat is called \"" + sub + "\" (hp str mag skl spd lck def res)");
                if (!number(value, &v)) return problem(key + ": \"" + value + "\" is no number");
                for (uint32_t i : recs) setNum(rec(t, i) + f->off + (uint32_t)s, f->kind, f->sgn, op, v, key);
                return;
            }
            std::vector<S> w = split(value, " \t,");
            if (w.size() != 1 && w.size() != f->n)
                return problem(key + ": " + std::to_string(f->n) + " numbers belong here, not " + std::to_string(w.size()));
            for (int s = 0; s < f->n; s++) {
                const S& x = w[w.size() == 1 ? 0 : (size_t)s];
                if (!number(x, &v)) return problem(key + ": \"" + x + "\" is no number");
                for (uint32_t i : recs) setNum(rec(t, i) + f->off + (uint32_t)s, f->kind, f->sgn, op, v, key);
            }
            return;
        }
        case RANGE: {
            std::vector<S> w = split(value, "- \t");
            double b = 0;
            if (w.empty() || w.size() > 2 || !number(w[0], &v) || !number(w.back(), &b))
                return problem(key + ": a range is one number or two, like 1-2");
            for (uint32_t i : recs) {
                setNum(rec(t, i) + f->off, U8, false, op, v, key);
                setNum(rec(t, i) + f->off + 1, U8, false, op, b, key);
            }
            return;
        }
        case MSG: return setMessage(t, *f, recs, value);
        case REF: {
            const Table& to = *tableOf(f->arg);
            std::vector<uint32_t> r;
            if (!value.empty() && lower(value) != "none") {
                r = find(to, value);
                if (r.empty()) return problem(S("no ") + to.one + " is called \"" + value + "\"" + hint(nearest(to, value)));
            }
            const S target = r.empty() ? "" : fe8.ptrStr(rec(to, r[0]));
            for (uint32_t i : recs) fe8.setPtrStr(rec(t, i) + f->off, target);
            return;
        }
        case WORDS: {
            std::vector<S> w = split(value, " \t,");
            if (w.size() == 1 && lower(w[0]) == "none") w.clear();
            if (w.size() > f->n) return problem(key + ": at most " + std::to_string(f->n));
            for (S& x : w)
                if ((x = listed(*f, key, x)).empty()) return;
            for (uint32_t i : recs)
                for (int s = 0; s < f->n; s++) fe8.setPtrStr(rec(t, i) + f->off + 4 * (uint32_t)s, (size_t)s < w.size() ? w[(size_t)s] : "");
            return;
        }
        case ID: {
            S x = value;
            if (lower(x) == "none") x.clear();
            else if (!startsWith(upper(x), f->arg)) x = f->arg + x;
            bool ok = true;
            for (uint32_t i : recs) fe8.setPtrStr(rec(t, i) + f->off, toSjis(x, &ok));
            return;
        }
        case RANKS: {
            struct R { int type; char letter; };
            std::vector<R> rs;
            auto one = [&](const S& type, const S& letter) {
                int n = 0;
                const S ty = lower(type) == "rod" ? "staff" : lower(type) == "flame" ? "fire" : lower(type);
                while (n < 8 && ty != kRankTypes[n]) n++;
                const char l = lower(letter) == "none" ? '-' : letter.size() == 1 ? (char)toupper((unsigned char)letter[0]) : 0;
                if (n == 8) return problem(key + ": no weapon type is called \"" + type + "\""), false;
                if (!l || !strchr("SABCDE-*", l)) return problem(key + ": \"" + letter + "\" is no rank (S A B C D E, - for none)"), false;
                rs.push_back({n, l});
                return true;
            };
            if (!sub.empty()) {
                if (!one(sub, value)) return;
            } else if (!value.empty() && lower(value) != "none") {
                for (const S& p : split(value, ",")) {
                    std::vector<S> w = split(p, " \t");
                    if (w.size() != 2) return problem(key + ": write \"sword D, lance C\"");
                    if (!one(w[0], w[1])) return;
                }
            }
            for (uint32_t i : recs) {
                S r = fe8.ptrStr(rec(t, i) + f->off);
                if (r.size() < 8) r = "---------";
                if (sub.empty()) for (int n = 0; n < 8; n++) r[(size_t)n] = '-';
                for (const R& x : rs) r[(size_t)x.type] = x.letter;
                fe8.setPtrStr(rec(t, i) + f->off, r);
            }
            return;
        }
        case SKILLS: {
            std::vector<S> w = split(value, ","), out;
            if (w.size() == 1 && lower(w[0]) == "none") w.clear();
            if (w.size() > f->n) return problem(key + ": at most " + std::to_string(f->n));
            for (const S& x : w) {
                out.push_back(listed(*f, key, x));
                if (out.back().empty()) return;
            }
            for (uint32_t i : recs)
                for (int s = 0; s < f->n; s++) fe8.setPtrStr(rec(t, i) + f->off + 4 * (uint32_t)s, (size_t)s < out.size() ? out[(size_t)s] : "");
            return;
        }
        }
    }

    /* the value as a patch would write it */
    S show(const Table& t, uint32_t i, const Field& f) {
        const uint32_t o = rec(t, i) + f.off;
        S r;
        switch (f.kind) {
        case U8: case S8: return std::to_string(get(o, f.sgn));
        case U16: return std::to_string(fe8.data[o] << 8 | fe8.data[o + 1]);
        case STATS:
            for (int s = 0; s < f.n; s++) r += (s ? " " : "") + std::to_string(get(o + (uint32_t)s, f.sgn));
            return r;
        case RANGE: return std::to_string(fe8.data[o]) + "-" + std::to_string(fe8.data[o + 1]);
        case MSG: return escape(message(fe8.ptrStr(o)));
        case REF: {
            const S v = toUtf8(fe8.ptrStr(o));
            const size_t p = strlen(tableOf(f.arg)->prefix);
            return v.size() > p ? v.substr(p) : v.empty() ? "none" : v;
        }
        case ID: {
            const S v = toUtf8(fe8.ptrStr(o));
            return v.empty() ? "none" : startsWith(v, f.arg) ? v.substr(strlen(f.arg)) : v;
        }
        case WORDS: case SKILLS:
            for (int s = 0; s < f.n; s++) {
                S v = fe8.ptrStr(o + 4 * (uint32_t)s);
                if (v.empty()) continue;
                if (f.kind == SKILLS) v = skillName(v).empty() ? v.substr(4) : skillName(v);
                r += (r.empty() ? "" : ", ") + v;
            }
            return r.empty() ? "none" : r;
        case RANKS: {
            const S v = fe8.ptrStr(o);
            for (size_t n = 0; n < 8 && n < v.size(); n++)
                if (v[n] != '-') r += (r.empty() ? "" : ", ") + S(kRankTypes[n]) + " " + v[n];
            return r.empty() ? "none" : r;
        }
        }
        return r;
    }
};

bool readText(const S& path, S* out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    char b[65536];
    for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) out->append(b, n);
    fclose(f);
    if (startsWith(*out, "\xEF\xBB\xBF")) out->erase(0, 3);
    return true;
}
bool isFile(const S& p) { struct stat st; return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode); }
bool isDir(const S& p) { struct stat st; return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }

/* key, operator and value of "key += value"; the operator is 0 for a plain = */
bool assignment(const S& line, S* key, char* op, S* value) {
    const size_t eq = line.find('=');
    if (eq == S::npos || eq == 0) return false;
    *op = strchr("+-*", line[eq - 1]) ? line[eq - 1] : 0;
    *key = trim(line.substr(0, eq - (*op ? 1 : 0)));
    *value = trim(line.substr(eq + 1));
    return !key->empty();
}
template <class F> void eachLine(Db& db, const Fe9Mod& m, const char* file, F fn) {
    S text;
    if (!readText(m.dir + "/data/" + file, &text)) return;
    int n = 0;
    for (size_t p = 0; p < text.size();) {
        size_t q = text.find('\n', p);
        S l = trim(text.substr(p, q == S::npos ? S::npos : q - p));
        p = q == S::npos ? text.size() : q + 1;
        db.where = m.id + "/data/" + file + ":" + std::to_string(++n);
        if (l.empty() || l[0] == ';' || l[0] == '#') continue;
        fn(l);
    }
}

bool load(Db& db, const std::vector<S>& messages, const Fe9ReadFile& read) {
    Bytes b;
    if (!read("FE8Data.bin", b) || !db.fe8.parse(b)) {
        fe9_mods_problem("FE8Data.bin cannot be read: no data patches");
        return false;
    }
    for (const S& m : messages)
        if (read(m, b)) {
            Container c;
            if (c.parse(b)) db.mess.emplace(m, std::move(c));
        }
    return true;
}
}  // namespace

void fe9_mods_problem(const std::string& text) {
    fprintf(stderr, "fe9-mods: problem: %s\n", text.c_str());
    gProblems.push_back(text);
}
const std::vector<std::string>& fe9_mods_problems(void) { return gProblems; }

std::string fe9_mods_root(void) {
    return getenv("FE9_MODS_DIR") ? getenv("FE9_MODS_DIR") : S(fe9_user_dir()) + "/mods";
}
std::vector<Fe9Mod> fe9_mods_enabled(void) {
    std::vector<Fe9Mod> r;
    const char* e = getenv("FE9_MODS");
    if (e && (!strcmp(e, "off") || !strcmp(e, "0"))) return r;
    const S root = fe9_mods_root();
    DIR* d = opendir(root.c_str());
    if (!d) return r;
    while (dirent* de = readdir(d)) {
        if (de->d_name[0] == '.') continue;
        Fe9Mod m;
        m.id = de->d_name;
        m.dir = root + "/" + m.id;
        const char* on = fe9_setting(("mods." + m.id).c_str());
        if ((on && !strcmp(on, "off")) || !isDir(m.dir)) continue;
        S ini;
        if (readText(m.dir + "/mod.ini", &ini))
            for (const S& l : split(ini, "\n")) {
                S k, v;
                char op;
                if (assignment(l, &k, &op, &v) && k == "priority") m.priority = atoi(v.c_str());
            }
        r.push_back(m);
    }
    closedir(d);
    std::sort(r.begin(), r.end(), [](const Fe9Mod& a, const Fe9Mod& b) { return a.priority != b.priority ? a.priority < b.priority : a.id < b.id; });
    return r;
}

void fe9_datamods_apply(const std::vector<Fe9Mod>& mods, const std::vector<std::string>& messages,
                        const Fe9ReadFile& read, const Fe9WriteFile& write) {
    std::vector<Fe9Mod> with;
    for (const Fe9Mod& m : mods)
        if (isDir(m.dir + "/data")) with.push_back(m);
    if (with.empty()) return;
    Db db;
    if (!load(db, messages, read)) return;
    const size_t before = gProblems.size();
    int n = 0;
    for (const Fe9Mod& m : with) {
        for (const Table& t : kTables) {
            std::vector<uint32_t> recs;
            bool section = false;
            eachLine(db, m, (S(t.file) + ".ini").c_str(), [&](const S& l) {
                if (l[0] == '[') {
                    const S want = trim(l.substr(1, l.find(']') == S::npos ? S::npos : l.find(']') - 1));
                    recs = db.find(t, want);
                    section = true;
                    if (recs.empty()) db.problem(S("no ") + t.one + " is called \"" + want + "\"" + Db::hint(db.nearest(t, want)));
                    return;
                }
                S k, v;
                char op;
                if (!assignment(l, &k, &op, &v)) return db.problem("\"" + l + "\" is no \"key = value\" line");
                if (!section) return db.problem(S("\"") + l + "\" stands before the first [" + t.one + "]");
                if (recs.empty()) return;
                /* a comment behind a value; names and help texts may contain a ; */
                if (k != "name" && k != "help") v = trim(v.substr(0, v.find(';')));
                db.set(t, recs, k, op, v);
                n++;
            });
        }
        eachLine(db, m, "text.ini", [&](const S& l) {
            S k, v;
            char op;
            if (!assignment(l, &k, &op, &v) || op) return db.problem("\"" + l + "\" is no \"LABEL = text\" line");
            bool ok = true;
            const S label = toSjis(k, &ok), text = toSjis(unescape(v), &ok);
            if (!ok) db.problem(k + ": the game's font has no such letter in \"" + v + "\"");
            bool hit = false;
            uint32_t o;
            for (auto& c : db.mess)
                if (c.second.label(label, &o)) c.second.setLabelStr(label, text), hit = true;
            if (!hit && db.common()) db.common()->setLabelStr(label, text);   /* a new one, for code mods */
            n++;
        });
    }
    if (db.fe8.changed) write("FE8Data.bin", db.fe8.build());
    for (auto& c : db.mess)
        if (c.second.changed) write(c.first, c.second.build());
    fprintf(stderr, "fe9-mods: data: %d change(s) from %zu mod(s), %zu problem(s)\n", n, with.size(), gProblems.size() - before);
}

std::string fe9_mods_create(const std::string& name, const Fe9ReadFile& read, std::string* error) {
    auto fail = [&](const S& why) { if (error) *error = why; return S(); };
    if (name.empty() || name[0] == '.' || name.find_first_of("/\\:*?\"<>|") != S::npos) return fail("\"" + name + "\" cannot be a folder name");
    const S root = fe9_mods_root(), dir = root + "/" + name;
    if (isDir(dir) || isFile(dir)) return fail(dir + " exists already");
    Db db;
    if (!load(db, {"Mess/common.m"}, read)) return fail("the game's data cannot be read");
#ifdef _WIN32
    auto mk = [](const S& p) { _mkdir(p.c_str()); };
#else
    auto mk = [](const S& p) { mkdir(p.c_str(), 0755); };
#endif
    mk(root);
    mk(dir);
    mk(dir + "/data");
    auto save = [&](const S& file, const S& text) {
        FILE* f = fopen((dir + "/" + file).c_str(), "wb");
        if (!f) return false;
        const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
        return fclose(f) == 0 && ok;
    };
    bool ok = save("mod.ini", "[mod]\nversion = 1\npriority = 0\n");
    for (const Table& t : kTables) {
        S o = S("; Every ") + t.one + " with its values on the disc. Remove the ; before a line to change it, then restart the game.\n"
              "; Stats: hp str mag skl spd lck def res" + (t.f == kItems ? " mov con" : "") + ". One of them: bases.str = 5. Also += -= *=. [*] is every " + t.one + ".\n";
        for (uint32_t i = 0; i < db.count(t); i++) {
            const S shown = db.name(t, i);
            o += "\n[" + db.id(t, i) + "]" + (shown.empty() ? "" : " ; " + shown) + "\n";
            for (int k = 0; k < t.nf; k++) {
                const S v = db.show(t, i, t.f[k]);
                if (v.empty()) continue;
                o += S(";") + t.f[k].key + " = " + v + "\n";
            }
        }
        ok = save(S("data/") + t.file + ".ini", o) && ok;
    }
    S o = "; The game's shared texts. Remove the ; before a line to change it. \\n starts a new line.\n\n";
    for (auto& l : db.common()->labels) o += ";" + toUtf8(l.second) + " = " + escape(toUtf8(db.common()->strAt(l.first))) + "\n";
    ok = save("data/text.ini", o) && ok;
    return ok ? dir : fail("cannot write into " + dir);
}
