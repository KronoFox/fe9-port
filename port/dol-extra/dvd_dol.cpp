/* dvd_dol.cpp: GameCube DVD file API over the extracted disc folder (P3, docs/port/P3_BOOT.md 6).
 * Taken over from the RD port (port/rvl-extra/dvd_rvl.cpp) without the mod overlay and the
 * battle-model replacements; PoR adds the directory API (DVDOpenDir / DVDReadDir).
 *
 * The file system is the disc's own FST (<files>/../sys/fst.bin), so entry numbers, directory
 * order and DVDConvertPathToEntrynum behave as on the GameCube; the data of entry n is read
 * from <files>/<path of n>. DVDInit also copies the disc ID (boot.bin 0x00-0x1F) to
 * 0x80000000 as the apploader does, and checks it is GFEE01.
 *
 * DVDFileInfo / DVDCommandBlock / DVDDir / DVDDirEntry are game memory with the GameCube
 * layout; the fields game code reads are written natively: cb.state (0x0C),
 * cb.transferredSize (0x20), startAddr (0x30), length (0x34). Reads are synchronous host
 * reads; the asynchronous variants complete through fe9_irq_post (the callback runs later as
 * an interrupt handler, as on the console). FE9_TRACE_DVD=1 logs lookups and reads.
 *
 * The root may also be a GameCube disc image (.iso / .gcm, also NKit .iso, or a compressed one:
 * CISO, GCZ, RVZ, WIA; disc_image.cpp, P7 app): then
 * boot.bin, the FST (boot.bin 0x424 offset, 0x428 size) and every file are read from the image
 * at their disc offsets, nothing is extracted.
 *
 * On top of the disc: files and patched data of the mods (applyMods, docs/port/MODDING.md), and
 * what only the Japanese disc has (openJapan).
 */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <dirent.h>
#include <algorithm>
#include <unistd.h>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <unordered_map>
#include <vector>
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <iconv.h>
#endif

#include "fe9/datamod.h"
#include "fe9/discimage.h"
#include "fe9/host.h"
#include "fe9/replacefile.h"

extern "C" const char* fe9_user_dir(void);           /* app_mac.cpp */
extern "C" const char* fe9_setting(const char* key);  /* app_mac.cpp */

namespace {
typedef std::vector<uint8_t> Bytes;
/* where the bytes of a file come from */
struct Source {
    enum { Disc, File, Memory, Japan } kind = Disc;   /* Disc, Japan: at `offset` of the image (Disc also a folder) */
    uint32_t offset = 0;
    std::string file;               /* File: host path */
    std::shared_ptr<Bytes> bytes;   /* Memory */
};
struct Entry {
    bool dir;
    uint32_t parent;   /* dir: parent entry */
    uint32_t next;     /* dir: first entry after the directory */
    uint32_t offset;   /* file: disc offset */
    uint32_t length;   /* file: bytes */
    uint32_t onDisc;   /* file: bytes without the mods; 0: not a file of the disc */
    std::string name;  /* FST name (Shift-JIS) */
    std::string path;  /* host path (UTF-8) relative to the files root */
    uint32_t wname;    /* window copy of the name (DVDReadDir), 0 until needed */
    Source src;
};
std::vector<Entry> gFst;
std::string gRoot = "orig/GFEE01/files";
uint32_t gCurDir;
bool gInit;
DiscImage& gIso = *new DiscImage;   /* open if the root is a disc image (never freed: reads at exit) */
DiscImage& gJapanIso = *new DiscImage;
std::mutex gDvdMu;
unsigned gReads;
bool trace() { static bool t = getenv("FE9_TRACE_DVD") != nullptr; return t; }

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* FST names are Shift-JIS; the extracted folder uses UTF-8 names */
std::string hostName(const std::string& sjis) {
    bool ascii = true;
    for (unsigned char c : sjis) if (c >= 0x80) { ascii = false; break; }
    if (ascii) return sjis;
#ifdef __APPLE__
    CFStringRef cf = CFStringCreateWithBytes(nullptr, (const UInt8*)sjis.data(), (CFIndex)sjis.size(),
                                             kCFStringEncodingShiftJIS, false);
    if (cf) {
        char buf[1024];
        bool ok = CFStringGetCString(cf, buf, sizeof buf, kCFStringEncodingUTF8);
        CFRelease(cf);
        if (ok) return buf;
    }
#elif defined(_WIN32)
    /* Windows: code page 932 (Shift-JIS with the Microsoft extensions) -> UTF-16 -> UTF-8 */
    wchar_t w[1024];
    int nw = MultiByteToWideChar(932, 0, sjis.data(), (int)sjis.size(), w, 1024);
    if (nw > 0) {
        char buf[3072];
        int nb = WideCharToMultiByte(CP_UTF8, 0, w, nw, buf, (int)sizeof buf - 1, NULL, NULL);
        if (nb > 0) { buf[nb] = 0; return buf; }
    }
#else
    /* glibc iconv (CP932 = Shift-JIS with the Microsoft extensions) */
    iconv_t cd = iconv_open("UTF-8", "CP932");
    if (cd != (iconv_t)-1) {
        char buf[1024];
        char* in = (char*)sjis.data();
        size_t inLeft = sjis.size(), outLeft = sizeof buf - 1;
        char* out = buf;
        size_t r = iconv(cd, &in, &inLeft, &out, &outLeft);
        iconv_close(cd);
        if (r != (size_t)-1) { *out = 0; return buf; }
    }
#endif
    return sjis;
}

std::unordered_map<std::string, uint32_t> gVirtual;   /* lower-case path -> entry of a mod-only file */
std::string lower(const std::string& p) {
    std::string l = p;
    for (char& c : l) c = (char)tolower((unsigned char)c);
    return l;
}

}  // namespace

/* The mod builder puts finished mods into <user dir>/mods/.new/<mod>, never in place of a folder this
   run may be using: the file list and the lengths above are read once, so a file replaced under a
   running game was cut off or missing (crash at the next load). They move in here, once, before
   anything reads the mods (mods.cpp fe9_mods_init, after the setup pages; applyMods). */
extern "C" void fe9_mods_install(void) {
    static bool done = false;
    const char* e = getenv("FE9_MODS");
    if (done || (e && (!strcmp(e, "off") || !strcmp(e, "0")))) return;
    done = true;
    namespace fs = std::filesystem;
    const fs::path root = fs::path(fe9_user_dir()) / "mods", from = root / ".new";
    std::error_code ec;
    std::vector<fs::path> built;
    for (fs::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->path().filename().string()[0] != '.' && it->path().extension() != ".old" && fs::is_regular_file(it->path() / "mod.ini", e2)) built.push_back(it->path());
    }
    for (const fs::path& n : built) {
        const fs::path to = root / n.filename(), old = root / (".old-" + n.filename().string());
        auto move = [](const fs::path& a, const fs::path& b) {
            return fe9::fileStep([&](std::error_code& e) { fs::rename(a, b, e); });
        };
        fs::remove_all(old, ec);
        const bool had = fs::exists(fs::symlink_status(to, ec));
        bool ok = !had || move(to, old);   /* a link (a mod of the package) moves as a link */
        if (ok && !move(n, to)) {
            ok = false;
            if (had) move(old, to);
        }
        if (ok) fs::remove_all(old, ec);
        fprintf(stderr, "fe9: mod %s %s\n", n.filename().string().c_str(), ok ? "installed" : "could not be installed: the old one stays");
    }
    fs::remove(from, ec);   /* only when empty */
}

namespace {
/* len bytes at off, which lie inside the file */
bool readAt(const Entry& x, void* dst, size_t len, uint32_t off) {
    if (x.src.kind == Source::Memory) {
        memcpy(dst, x.src.bytes->data() + off, len);
        return true;
    }
    if (x.src.kind == Source::Japan) return gJapanIso.read(dst, len, (uint64_t)x.src.offset + off);
    if (x.src.kind == Source::Disc && gIso.isOpen()) return gIso.read(dst, len, (uint64_t)x.src.offset + off);
    const std::string path = x.src.kind == Source::File ? x.src.file : gRoot + "/" + x.path;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        fprintf(stderr, "fe9: DVD: cannot open %s\n", path.c_str());
        return false;
    }
    const bool ok = fseek(f, (long)off, SEEK_SET) == 0 && fread(dst, 1, len, f) == len;
    fclose(f);
    return ok;
}
bool readAll(const Entry& x, Bytes& out) {
    out.assign(x.length, 0);
    return !x.length || readAt(x, out.data(), x.length, 0);
}

bool openDisc(const std::string& root, DiscImage& iso, uint8_t* boot, Bytes& fst, std::string* from) {
    struct stat st;
    if (stat(root.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
        *from = root;
        if (iso.open(root) != DiscImage::Ok || !iso.read(boot, 0x440, 0)) return false;
        const uint32_t at = be32(boot + 0x424), size = be32(boot + 0x428);
        if (!size || size > (64u << 20)) return false;
        fst.resize(size);
        return iso.read(fst.data(), size, at);
    }
    const std::string sys = root + "/../sys/";
    *from = sys + "fst.bin";
    auto slurp = [](const std::string& p, Bytes& out) {
        FILE* f = fopen(p.c_str(), "rb");
        if (!f) return false;
        uint8_t b[65536];
        for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) out.insert(out.end(), b, b + n);
        fclose(f);
        return true;
    };
    Bytes b;
    if (!slurp(sys + "boot.bin", b) || b.size() < 0x20) return false;
    memcpy(boot, b.data(), std::min<size_t>(b.size(), 0x440));
    return slurp(*from, fst) && fst.size() > 12;
}
void parseFst(const Bytes& d, std::vector<Entry>& fst) {
    const uint32_t count = std::min<uint32_t>(be32(&d[8]), (uint32_t)(d.size() / 12));
    const Bytes names(d.begin() + (long)count * 12, d.end());
    fst.resize(count);
    std::vector<uint32_t> stack;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* e = &d[i * 12];
        Entry& x = fst[i];
        x.dir = e[0] != 0;
        const uint32_t nm = be32(e) & 0xFFFFFF;
        if (i && nm < names.size()) x.name.assign((const char*)&names[nm], strnlen((const char*)&names[nm], names.size() - nm));
        while (!stack.empty() && fst[stack.back()].next <= i) stack.pop_back();
        std::string base = stack.empty() || stack.back() == 0 ? "" : fst[stack.back()].path + "/";
        x.path = i ? base + hostName(x.name) : "";
        x.wname = 0;
        if (x.dir) {
            x.parent = be32(e + 4);
            x.next = be32(e + 8);
            stack.push_back(i);
        } else {
            x.src.offset = x.offset = be32(e + 4);
            x.length = x.onDisc = be32(e + 8);
        }
    }
}

/* a file that is not on the disc: an extra entry after the FST, found by path (find's fallback),
   not listed by DVDReadDir */
uint32_t addFile(const std::string& path, const Source& src, uint32_t length) {
    Entry x{};
    x.name = path.substr(path.rfind('/') + 1);   /* npos + 1 = 0 */
    x.path = path;
    x.src = src;
    x.length = length;
    const uint32_t i = (uint32_t)gFst.size();
    gVirtual[lower(path)] = i;
    gFst.push_back(x);
    return i;
}

bool gJapan;                                      /* the Japanese disc is there (openJapan) */
std::unordered_map<uint32_t, uint32_t> gVoices;   /* entry of a movie -> its Japanese version */

/* ---- archives: "pack" (tools/formats/pack.py), LZ10-compressed as .cmp ---- */
Bytes lz10(const Bytes& in) {
    if (in.size() < 4 || in[0] != 0x10) return in;
    Bytes out((size_t)in[1] | (size_t)in[2] << 8 | (size_t)in[3] << 16);
    size_t o = 0, p = 4;
    while (o < out.size() && p < in.size()) {
        uint8_t flags = in[p++];
        for (int b = 0; b < 8 && o < out.size(); b++, flags <<= 1) {
            if (!(flags & 0x80)) {
                if (p >= in.size()) return {};
                out[o++] = in[p++];
                continue;
            }
            if (p + 1 >= in.size()) return {};
            const size_t len = (size_t)(in[p] >> 4) + 3, back = ((size_t)(in[p] & 15) << 8 | in[p + 1]) + 1;
            p += 2;
            if (back > o) return {};
            for (size_t k = 0; k < len && o < out.size(); k++, o++) out[o] = out[o - back];
        }
    }
    return out;
}
/* one file of a "pack" archive (tools/formats/pack.py) */
bool packed(const Bytes& pack, const char* name, Bytes& out) {
    if (pack.size() < 8 || memcmp(pack.data(), "pack", 4)) return false;
    const size_t n = (size_t)pack[4] << 8 | pack[5];
    for (size_t i = 0; i < n && 24 + 16 * i <= pack.size(); i++) {
        const uint8_t* e = &pack[8 + 16 * i];
        const size_t nm = be32(e + 4), at = be32(e + 8), size = be32(e + 12);
        if (nm + strlen(name) + 1 > pack.size() || strncasecmp((const char*)&pack[nm], name, strlen(name) + 1)) continue;
        if (at > pack.size() || size > pack.size() - at) return false;
        out.assign(pack.begin() + (long)at, pack.begin() + (long)(at + size));
        return true;
    }
    return false;
}
Bytes toLz10(const Bytes& in) {
    Bytes out{0x10, (uint8_t)in.size(), (uint8_t)(in.size() >> 8), (uint8_t)(in.size() >> 16)};
    std::vector<int> head(1 << 15, -1), prev(in.size(), -1);   /* the positions with the same three bytes */
    auto add = [&](size_t p) {
        if (p + 2 >= in.size()) return;
        int& h = head[((uint32_t)in[p] << 10 ^ (uint32_t)in[p + 1] << 5 ^ in[p + 2]) & 0x7FFF];
        prev[p] = h;
        h = (int)p;
    };
    size_t p = 0, flags = 0;
    for (int bit = 0; p < in.size(); bit = (bit + 1) & 7) {
        if (!bit) flags = out.size(), out.push_back(0);
        size_t best = 0, back = 0;
        const size_t most = std::min<size_t>(18, in.size() - p);
        add(p);
        int q = prev[p];
        for (int tries = 0; q >= 0 && p - (size_t)q <= 0x1000 && tries < 64 && best < most; q = prev[(size_t)q], tries++) {
            size_t n = 0;
            while (n < most && in[(size_t)q + n] == in[p + n]) n++;
            if (n > best) best = n, back = p - (size_t)q;
        }
        if (best < 3) {
            out.push_back(in[p++]);
            continue;
        }
        out[flags] |= (uint8_t)(0x80 >> bit);
        out.push_back((uint8_t)((best - 3) << 4 | (back - 1) >> 8));
        out.push_back((uint8_t)(back - 1));
        for (size_t i = 1; i < best; i++) add(p + i);
        p += best;
    }
    while (out.size() & 3) out.push_back(0);
    return out;
}
/* the archive with some files replaced: `with` gives the new bytes of a file, or false to keep it;
   empty when nothing was replaced */
Bytes repack(const Bytes& pack, const std::function<bool(const std::string&, Bytes&)>& with) {
    if (pack.size() < 8 || memcmp(pack.data(), "pack", 4)) return {};
    const size_t n = (size_t)pack[4] << 8 | pack[5];
    Bytes out;
    bool any = false;
    size_t names = pack.size();   /* everything in front of the first file stays: entries, names */
    for (size_t i = 0; i < n && 24 + 16 * i <= pack.size(); i++) names = std::min<size_t>(names, be32(&pack[8 + 16 * i + 8]));
    out.assign(pack.begin(), pack.begin() + (long)names);
    for (size_t i = 0; i < n && 24 + 16 * i <= names; i++) {
        const size_t nm = be32(&pack[8 + 16 * i + 4]), at = be32(&pack[8 + 16 * i + 8]), size = be32(&pack[8 + 16 * i + 12]);
        if (nm >= names || at > pack.size() || size > pack.size() - at) return {};
        Bytes b;
        if (with((const char*)&pack[nm], b)) any = true;
        else b.assign(pack.begin() + (long)at, pack.begin() + (long)(at + size));
        while (out.size() & 31) out.push_back(0);
        const uint32_t v[2] = {(uint32_t)out.size(), (uint32_t)b.size()};
        for (int k = 0; k < 8; k++) out[8 + 16 * i + 8 + (size_t)k] = (uint8_t)(v[k / 4] >> (24 - 8 * (k & 3)));
        out.insert(out.end(), b.begin(), b.end());
    }
    while (out.size() & 31) out.push_back(0);
    return any ? out : Bytes();
}

/* ---- the mods (docs/port/MODDING.md): <mod>/files/<disc path> replaces the disc's file or adds a
   new one, <mod>/data/ *.ini changes the game's data over that. The FST entry number stays, the
   length is the new file's; a later mod (priority, then name) wins. At start.
   The game reads some files from an archive and never the loose copy next to it (FE8Data.bin, the
   fonts and icons from system.cmp): a changed copy goes into the archive too, unless a later mod
   brings the archive itself. ---- */
const char* const kArchives[] = {"system.cmp", "title.cmp", "window/butai.cmp", "zdbx.cmp", "xcam/bam1/cam.cmp",
                                 "xcam/bec1/cam.cmp", "xcam/fig1/cam.cmp", "xcam/magic/cam.cmp",
                                 "xcam/magic/magic.cmp", "xcam/pek1/cam.cmp"};
bool gCheckOnly;   /* --check-mods: a game may be running, its mods folder stays as it is */
void applyMods() {
    if (!gCheckOnly) fe9_mods_install();
    const std::vector<Fe9Mod> mods = fe9_mods_enabled();
    if (mods.empty()) return;
    std::unordered_map<std::string, uint32_t> at;
    std::vector<std::string> messages;
    for (uint32_t i = 0; i < gFst.size(); i++) {
        if (gFst[i].dir) continue;
        const std::string l = at.emplace(lower(gFst[i].path), i).first->first;
        if (l.rfind("mess/", 0) == 0 && l.size() > 7 && !l.compare(l.size() - 2, 2, ".m")) messages.push_back(gFst[i].path);
    }
    const uint32_t onDisc = (uint32_t)gFst.size();
    unsigned replaced = 0, added = 0;
    std::unordered_map<uint32_t, int> by;   /* entry -> number of the mod that changed it, from 1 */
    int number = 0;
    for (const Fe9Mod& m : mods) {
        number++;
        std::vector<std::string> stack{""};
        while (!stack.empty()) {
            const std::string rel = stack.back();
            stack.pop_back();
            DIR* d = opendir((m.dir + "/files" + rel).c_str());
            if (!d) continue;
            while (dirent* de = readdir(d)) {
                if (de->d_name[0] == '.') continue;
                const std::string r = rel + "/" + de->d_name, path = r.substr(1);
                struct stat st;
                Source src;
                src.kind = Source::File;
                src.file = m.dir + "/files" + r;
                if (stat(src.file.c_str(), &st) != 0) continue;
                if (S_ISDIR(st.st_mode)) {
                    stack.push_back(r);
                    continue;
                }
                auto it = at.find(lower(path));
                if (it == at.end()) {
                    at[lower(path)] = addFile(path, src, (uint32_t)st.st_size);
                    added++;
                    continue;
                }
                Entry& x = gFst[it->second];
                gVoices.erase(it->second);
                by[it->second] = number;
                x.src = src;
                x.length = (uint32_t)st.st_size;
                if (it->second < onDisc) {
                    replaced++;
                    fprintf(stderr, "fe9: DVD: mod %s replaces %s (%u bytes)\n", m.id.c_str(), x.path.c_str(), x.length);
                }
            }
            closedir(d);
        }
    }
    if (replaced) fprintf(stderr, "fe9: DVD: %u disc file(s) replaced by mods\n", replaced);
    if (added) fprintf(stderr, "fe9: DVD: %u file(s) added by mods\n", added);
    auto memory = [&](uint32_t i, Bytes&& bytes) {
        Entry& x = gFst[i];
        if (const char* dir = getenv("FE9_DATA_OUT")) {   /* test aid: the patched files, in one folder */
            if (FILE* f = fopen((std::string(dir) + "/" + x.path.substr(x.path.rfind('/') + 1)).c_str(), "wb")) {
                fwrite(bytes.data(), 1, bytes.size(), f);
                fclose(f);
            }
        }
        x.src = Source();
        x.src.kind = Source::Memory;
        x.src.bytes = std::make_shared<Bytes>(std::move(bytes));
        x.length = (uint32_t)x.src.bytes->size();
    };
    /* the loose file `name` stands for in archive `a`: a path from the root, or next to the archive */
    auto loose = [&](const std::string& a, const std::string& name) -> int64_t {
        auto it = at.find(lower(name));
        if (it == at.end() && a.find('/') != std::string::npos) it = at.find(lower(a.substr(0, a.rfind('/') + 1) + name));
        return it == at.end() ? -1 : (int64_t)it->second;
    };
    fe9_datamods_apply(mods, messages,
        [&](const std::string& path, Bytes& out) {
            auto it = at.find(lower(path)), sys = at.find("system.cmp");
            if (it == at.end()) return false;
            Bytes pack;
            if (sys != at.end() && by.count(sys->second) && by[sys->second] > by[it->second] && readAll(gFst[sys->second], pack) &&
                packed(lz10(pack), path.c_str(), out)) return true;
            return readAll(gFst[it->second], out);
        },
        [&](const std::string& path, Bytes&& bytes) {
            const uint32_t i = at.at(lower(path));
            by[i] = number + 1;
            memory(i, std::move(bytes));
        });
    if (by.empty()) return;
    for (const char* a : kArchives) {
        auto it = at.find(a);
        Bytes b;
        if (it == at.end()) continue;
        const int own = by.count(it->second) ? by[it->second] : 0;
        bool any = false;
        for (auto& c : by) any |= c.second > own;
        if (!any || !readAll(gFst[it->second], b)) continue;
        const bool lz = !b.empty() && b[0] == 0x10;
        Bytes out = repack(lz ? lz10(b) : b, [&](const std::string& name, Bytes& with) {
            const int64_t i = loose(a, name);
            return i >= 0 && by.count((uint32_t)i) && by[(uint32_t)i] > own && readAll(gFst[(uint32_t)i], with);
        });
        if (out.empty()) continue;
        memory(it->second, lz ? toLz10(out) : std::move(out));
        fprintf(stderr, "fe9: DVD: %s: mod files put in (%u bytes)\n", a, gFst[it->second].length);
    }
}

/* ---- the Japanese disc (settings.ini disc.japan, an image or an extracted folder): the enemy
   lists of Maniac, as zmap/<map>/dispos_maniac.bin (gameplay.cpp fe9_maniac_list), and the movies
   with Japanese voices (movies.japanese) ---- */
bool openJapan(std::string root, std::string* error) {
    struct stat st;
    if (stat((root + "/files").c_str(), &st) == 0) root += "/files";
    uint8_t boot[0x440] = {};
    Bytes d;
    std::string from;
    if (!openDisc(root, gJapanIso, boot, d, &from)) {
        *error = "This is neither a GameCube disc image nor an extracted disc.";
        return false;
    }
    if (memcmp(boot, "GFEJ01", 6)) {
        *error = "This is not the Japanese disc of the game (Souen no Kiseki, GFEJ01) but " + std::string((const char*)boot, 6) + ".";
        return false;
    }
    std::vector<Entry> fst;
    parseFst(d, fst);
    auto source = [&](const Entry& e) {
        Source s = e.src;
        s.kind = gJapanIso.isOpen() ? Source::Japan : Source::File;
        s.file = root + "/" + e.path;
        return s;
    };
    unsigned maps = 0;
    for (Entry& e : fst) {
        if (e.dir) continue;
        const std::string l = lower(e.path);
        const size_t cut = l.rfind('/');
        e.src = source(e);
        if (l.rfind("zmap/", 0) == 0 && l.compare(cut, std::string::npos, "/dispos.cmp") == 0) {
            Bytes b;
            Source s;
            s.kind = Source::Memory;
            s.bytes = std::make_shared<Bytes>();
            const std::string path = e.path.substr(0, cut) + "/dispos_maniac.bin";
            if (gVirtual.count(lower(path)) || !readAll(e, b) || !packed(lz10(b), "dispos_m.bin", *s.bytes)) continue;
            addFile(path, s, (uint32_t)s.bytes->size());
            maps++;
        }
        for (const char* v : {"movie/opening.thp", "movie/s01.thp", "movie/s02.thp", "movie/s05.thp", "movie/s08.thp",
                              "sound/gcfe_bgm_evt_ashnard2_32k.stm"})
            if (l == v)
                for (uint32_t i = 0; i < gFst.size(); i++)
                    if (!gFst[i].dir && gFst[i].src.kind == Source::Disc && lower(gFst[i].path) == l && !gVoices.count(i)) {
                        gVoices[i] = addFile("japan/" + e.path, e.src, e.length);
                        break;
                    }
    }
    gJapan = maps != 0;
    if (!gJapan) *error = "The Japanese disc has no enemy lists. The file may be damaged.";
    fprintf(stderr, "fe9: DVD: Japanese disc %s: %u Maniac map(s), %zu movie(s)\n", from.c_str(), maps, gVoices.size());
    return gJapan;
}

void loadFst() {
    if (gInit) return;
    gInit = true;
    uint8_t boot[0x440] = {};
    Bytes d;
    std::string from;
    if (!openDisc(gRoot, gIso, boot, d, &from)) {
        fprintf(stderr, "fe9: DVD: cannot read %s\n", from.c_str());
        exit(2);
    }
    parseFst(d, gFst);
    /* disc ID at 0x80000000 (OSBootInfo.diskID) */
    memcpy(FE9_WII(0x80000000), boot, 0x20);
    if (memcmp(FE9_WII(0x80000000), "GFEE01", 6))
        fprintf(stderr, "fe9: DVD: warning: disc ID is %.6s, not GFEE01\n", (const char*)FE9_WII(0x80000000));
    fprintf(stderr, "fe9: DVD: %zu FST entries from %s\n", gFst.size(), from.c_str());
    const char* japan = fe9_setting("disc.japan");
    std::string error;
    if (japan && *japan && !openJapan(japan, &error)) fe9_mods_problem("Japanese disc " + std::string(japan) + ": " + error);
    applyMods();
    gFst.reserve(gFst.size() + 256);   /* a Japanese disc chosen later adds files: nothing may move then */
}

int32_t find(const char* path) {
    uint32_t dir = *path == '/' ? 0 : gCurDir;
    const char* p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char* e = p;
        while (*e && *e != '/') e++;
        size_t len = (size_t)(e - p);
        if (len == 1 && p[0] == '.') {
        } else if (len == 2 && p[0] == '.' && p[1] == '.') {
            dir = gFst[dir].parent;
        } else {
            uint32_t found = 0;
            for (uint32_t i = dir + 1; i < gFst[dir].next;) {
                if (gFst[i].name.size() == len && !strncasecmp(gFst[i].name.c_str(), p, len)) {
                    found = i;
                    break;
                }
                i = gFst[i].dir ? gFst[i].next : i + 1;
            }
            if (!found) {
                if (gVirtual.empty()) return -1;
                /* mod-only file: whole path relative to the start directory */
                std::string full = dir ? gFst[dir].path + "/" + std::string(p) : std::string(p);
                auto it = gVirtual.find(lower(full));
                return it == gVirtual.end() ? -1 : (int32_t)it->second;
            }
            if (!*e) return (int32_t)found;
            if (!gFst[found].dir) return -1;
            dir = found;
        }
        p = e;
    }
    return (int32_t)dir;
}
int32_t lookup(const char* path) {
    loadFst();
    const int32_t e = find(path);
    auto it = e < 0 ? gVoices.end() : gVoices.find((uint32_t)e);
    if (it == gVoices.end()) return e;
    const char* on = fe9_setting("movies.japanese");
    return on && !strcmp(on, "on") ? (int32_t)it->second : e;
}

void setU32(void* o, unsigned off, uint32_t v) { memcpy((uint8_t*)o + off, &v, 4); }
uint32_t getU32(const void* o, unsigned off) { uint32_t v; memcpy(&v, (const uint8_t*)o + off, 4); return v; }
enum { CB_STATE = 0x0C, CB_TRANSFERRED = 0x20, FI_START = 0x30, FI_LENGTH = 0x34, FI_CALLBACK = 0x38 };

std::unordered_map<uintptr_t, uint32_t> gOpen;   /* DVDFileInfo* -> entry */

/* recent read paths, for the FE9_PAD_CTL "until FILE" wait (pad_dol.cpp) */
std::mutex gSeenMu;
std::deque<std::pair<unsigned, std::string>> gSeen;   /* (read number, lower-case path) */
unsigned gLoadReads;   /* reads of files other than streams (.stm audio, .thp movies) */
bool isStream(const std::string& p) {
    size_t n = p.size();
    return n > 4 && (!strcasecmp(p.c_str() + n - 4, ".stm") || !strcasecmp(p.c_str() + n - 4, ".thp"));
}
void noteRead(const std::string& path, unsigned n) {
    if (!isStream(path)) gLoadReads++;
    std::string l = path;
    for (char& c : l) c = (char)tolower((unsigned char)c);
    std::lock_guard<std::mutex> g(gSeenMu);
    gSeen.push_back({n, l});
    if (gSeen.size() > 16384) gSeen.pop_front();   /* a title or chapter load reads ~700 entries */
}
int32_t readEntry(uint32_t ent, void* dst, int32_t len, int32_t off) {
    dst = fe9_wptr(dst);
    const Entry& x = gFst[ent];
    if (off < 0 || len < 0) return -1;
    /* the drive reads whole 32-byte units: a read past the end of the file (sizes rounded up
       to 0x20) transfers the full length; the host zero-fills that tail */
    int32_t want = len;
    if ((uint32_t)off >= x.length) len = 0;
    else if ((uint32_t)off + (uint32_t)len > x.length) len = (int32_t)(x.length - (uint32_t)off);
    if (want > len) memset((uint8_t*)dst + len, 0, (size_t)(want - len));
    if (!len) return want;
    const bool ok = readAt(x, dst, (size_t)len, (uint32_t)off);
    gReads++;
    noteRead(x.path, gReads);
    if (!ok) fprintf(stderr, "fe9: DVD: short read %s +%#x %#x -> %p\n", x.path.c_str(), off, len, dst);
    if (trace() || off == 0)
        fprintf(stderr, "fe9: DVD read %s +%#x %#x -> %#lx\n", x.path.c_str(), off, len,
                (unsigned long)((uintptr_t)dst - fe9_win));
    return ok ? want : -1;
}

struct Pending {
    void* fi;
    int32_t result;
    void (*cb)(int32_t, void*);
    bool canceled = false;
    bool paced = false;   /* from the pacing thread: report the delivery */
    bool stream = false;  /* a .stm / .thp read (not counted by fe9_dvd_busy) */
};
void pacedDelivered();
/* Asynchronous reads whose completion has not run yet, by command block. DVDCancel takes
   the entry out (as the SDK takes a waiting / busy block out of the drive queue): the file
   cache (text_8005C8D8 Release) cancels an in-flight read, frees its buffer and clears the
   entry, so the success callback must not run afterwards. With paced completions it did:
   the callback queued a cleared / reused cache entry and the cache thread decompressed into
   freed memory (SIGBUS in the event script VM fn_80011D20 / fn_80018B24, fn_800B26B0, right
   after the base load, only under host load). Touched on the CPU only (game code and
   interrupt handlers), so no lock. */
std::unordered_map<uintptr_t, Pending*> gInFlight;
void complete(void* p) {
    Pending* q = (Pending*)p;
    if (!q->canceled) {
        auto it = gInFlight.find((uintptr_t)q->fi);
        if (it != gInFlight.end() && it->second == q) gInFlight.erase(it);
        setU32(q->fi, CB_STATE, 0);
        if (q->cb) q->cb(q->result, q->fi);
    }
    if (q->paced) pacedDelivered();
    delete q;
}

/* window copy of an FST name (DVDDirEntry.name is a 32-bit pointer) */
uint32_t wname(uint32_t ent) {
    Entry& x = gFst[ent];
    if (!x.wname) {
        char* c = (char*)fe9_alloc(x.name.size() + 1, 4);
        memcpy(c, x.name.c_str(), x.name.size() + 1);
        x.wname = (uint32_t)((uintptr_t)c - fe9_win);
    }
    return x.wname;
}
} /* namespace */

/* a whole disc file (mod overlays applied) into a host buffer, for the port's own use (the
   game-styled mod menu reads its window art and font this way, gamemenu.cpp). Not counted as a
   game read (the FE9_PAD_CTL settle / until waits). */
bool fe9_dvd_read_disc(const std::string& path, std::vector<uint8_t>& out) {
    int32_t e = lookup(("/" + path).c_str());
    if (e <= 0 || gFst[(uint32_t)e].dir) return false;
    return readAll(gFst[(uint32_t)e], out);
}
/* the same without the mods */
bool fe9_dvd_read_original(const std::string& path, std::vector<uint8_t>& out) {
    loadFst();
    const int32_t e = find(("/" + path).c_str());
    if (e <= 0 || gFst[(uint32_t)e].dir || !gFst[(uint32_t)e].onDisc) return false;
    Entry x = gFst[(uint32_t)e];
    x.src = Source();
    x.src.offset = x.offset;
    x.length = x.onDisc;
    return readAll(x, out);
}
/* game thread: takes the Japanese disc into use at once */
bool fe9_dvd_open_japan(const std::string& path, std::string* error) {
    loadFst();
    return openJapan(path, error);
}

extern "C" {

void fe9_dvd_set_root(const char* files) { gRoot = files; }
unsigned fe9_dvd_reads(void) { return gReads; }
int fe9_dvd_japan(void) { return gJapan; }
/* asynchronous reads whose completion has not run yet (game CPU only, like gInFlight) */
int fe9_dvd_busy(void) {
    for (auto& kv : gInFlight)
        if (!kv.second->stream) return 1;
    return 0;
}
/* reads of non-stream files (FE9_PAD_CTL settle: streaming BGM never stops reading) */
unsigned fe9_dvd_load_reads(void) { return gLoadReads; }
/* 1 if a read of a path containing `part` (lower case) had a read number > since */
int fe9_dvd_seen(const char* part, unsigned since) {
    std::lock_guard<std::mutex> g(gSeenMu);
    for (auto it = gSeen.rbegin(); it != gSeen.rend() && it->first > since; ++it)
        if (it->second.find(part) != std::string::npos) return 1;
    return 0;
}

/* host path lookup without the miss message (battlemodels.cpp) */
int fe9_dvd_exists(const char* path) { return lookup(path) >= 0; }
void DVDInit(void) { loadFst(); }
void fe9_dvd_check_only(void) { gCheckOnly = true; }
void DVDSetAutoFatalMessaging(int on) { (void)on; }
int DVDSetAutoInvalidation(int on) { (void)on; return 1; }
int32_t DVDGetDriveStatus(void) { return 0; /* DVD_STATE_END: idle */ }
int32_t DVDConvertPathToEntrynum(const char* path) {
    path = (const char*)fe9_wptr(path);
    int32_t r = lookup(path);
    if (trace() || r < 0) fprintf(stderr, "fe9: DVD path %s -> %d\n", path, r);
    return r;
}
int DVDChangeDir(const char* path) {
    int32_t e = lookup((const char*)fe9_wptr(path));
    if (e < 0 || !gFst[(uint32_t)e].dir) return 0;
    gCurDir = (uint32_t)e;
    return 1;
}
int DVDGetCurrentDir(char* path, uint32_t max) {
    snprintf((char*)fe9_wptr(path), max, "/%s", gFst[gCurDir].path.c_str());
    return 1;
}
int DVDFastOpen(int32_t ent, void* fi) {
    fi = fe9_wptr(fi);
    loadFst();
    if (ent < 0 || (uint32_t)ent >= gFst.size() || gFst[(uint32_t)ent].dir) return 0;
    /* as the SDK: only the file fields and the command state; cb.userData (0x2C) is the
       caller's */
    setU32(fi, CB_STATE, 0);
    setU32(fi, FI_CALLBACK, 0);
    std::lock_guard<std::mutex> g(gDvdMu);
    setU32(fi, FI_START, gFst[(uint32_t)ent].offset);
    setU32(fi, FI_LENGTH, gFst[(uint32_t)ent].length);
    gOpen[(uintptr_t)fi] = (uint32_t)ent;
    return 1;
}
int DVDOpen(const char* path, void* fi) {
    fi = fe9_wptr(fi);
    int32_t e = DVDConvertPathToEntrynum(path);
    if (e < 0) return 0;
    return DVDFastOpen(e, fi);
}
int DVDClose(void* fi) {
    fi = fe9_wptr(fi);
    std::lock_guard<std::mutex> g(gDvdMu);
    gOpen.erase((uintptr_t)fi);
    return 1;
}
static int32_t entOf(void* fi) {
    std::lock_guard<std::mutex> g(gDvdMu);
    auto it = gOpen.find((uintptr_t)fi);
    return it == gOpen.end() ? -1 : (int32_t)it->second;
}
int32_t DVDReadPrio(void* fi, void* dst, int32_t len, int32_t off, int32_t prio) {
    fi = fe9_wptr(fi);
    (void)prio;
    int32_t ent = entOf(fi);
    if (ent < 0) return -1;
    int32_t r = readEntry((uint32_t)ent, dst, len, off);
    setU32(fi, CB_TRANSFERRED, r > 0 ? (uint32_t)r : 0);
    setU32(fi, CB_STATE, 0);
    return r;
}
int32_t DVDRead(void* fi, void* dst, int32_t len, int32_t off) { return DVDReadPrio(fi, dst, len, off, 2); }
/* Paced completions. The host read is instant, so a burst of DVDReadAsync calls (Restart
   Chapter loads ~70 unit packs in a row) completed all at once: the callbacks ran in one
   interrupt delivery, and the file cache's 64-slot work ring (fn_8005E070 -> fn_8005BE48)
   overflowed before its thread ran. The lost entries never got their done flag and the main
   thread waited in fn_8005D474 forever (VIFlush stopped, retraces went on). As on the console,
   completions come one after another, each after a short transfer time
   (0.2 ms + len / 64 MB/s, ~20x the GameCube drive); FE9_DVD_INSTANT=1 restores the old
   behaviour.
   Like the drive, the next transfer starts only after the previous completion interrupt has
   been delivered: posting on a wall-clock schedule alone still queued many completions while
   the running thread did not poll (host load), and one delivery ran them all (64 unit-pack /
   face completions at the base menu filled the ring exactly: indices equal, "empty", stall at
   VIFlush ~4032 in the save_* regress scenarios under -j 15). And at most one per yield /
   blocking wait of a game thread (below). */
extern "C" unsigned fe9_os_yield_seq(void);   /* os_dol.cpp */
namespace {
struct Paced { int64_t costUs; Pending* p; };
std::mutex gPaceMu;
std::condition_variable gPaceCv;
std::deque<Paced> gPaceQ;
uint64_t gPosted, gDone;   /* completions posted / delivered (guarded by gPaceMu) */
unsigned gPaceYield = ~0u;
void paceThread() {
    std::unique_lock<std::mutex> lk(gPaceMu);
    for (;;) {
        gPaceCv.wait(lk, [] { return !gPaceQ.empty() && gDone == gPosted; });
        Paced x = gPaceQ.front();
        gPaceQ.pop_front();
        lk.unlock();
        std::this_thread::sleep_for(std::chrono::microseconds(x.costUs));
        /* one completion per yield / blocking wait of a game thread: the file cache's loader
           thread runs only when the main thread yields, and its work ring has 64 slots. With the
           interrupts now also delivered inside fault-heavy code (os_dol fe9_os_fault_poll), a
           time pacing alone let ~70 completions in while the main thread issued its reads (the
           Restart Chapter stall again). On the console the drive is slow enough for this. */
        while (fe9_os_yield_seq() == gPaceYield) std::this_thread::sleep_for(std::chrono::microseconds(200));
        gPaceYield = fe9_os_yield_seq();
        lk.lock();
        gPosted++;
        lk.unlock();
        fe9_irq_post(complete, x.p);
        lk.lock();
    }
}
void postCompletion(Pending* p, int32_t len) {
    static const bool instant = getenv("FE9_DVD_INSTANT") != nullptr;
    p->paced = !instant;
    if (instant) { fe9_irq_post(complete, p); return; }
    static std::once_flag once;
    std::call_once(once, [] { std::thread(paceThread).detach(); });
    std::lock_guard<std::mutex> g(gPaceMu);
    gPaceQ.push_back({200 + (len > 0 ? (int64_t)len / 64 : 0), p});   /* 64 MB/s ~ 64 bytes/us */
    gPaceCv.notify_one();
}
void pacedDelivered() {
    std::lock_guard<std::mutex> g(gPaceMu);
    gDone++;
    gPaceCv.notify_one();
}
}  // namespace
int DVDReadAsyncPrio(void* fi, void* dst, int32_t len, int32_t off, void (*cb)(int32_t, void*), int32_t prio) {
    fi = fe9_wptr(fi);
    (void)prio;
    int32_t ent = entOf(fi);
    if (ent < 0) return 0;
    setU32(fi, CB_STATE, 1);   /* busy until the completion interrupt */
    int32_t r = readEntry((uint32_t)ent, dst, len, off);
    setU32(fi, CB_TRANSFERRED, r > 0 ? (uint32_t)r : 0);
    Pending* q = new Pending{fi, r, cb};
    q->stream = isStream(gFst[(uint32_t)ent].path);
    Pending*& slot = gInFlight[(uintptr_t)fi];
    if (slot) slot->canceled = true;   /* a block is reused only after its completion (SDK) */
    slot = q;
    postCompletion(q, len);
    return 1;
}
int DVDReadAsync(void* fi, void* dst, int32_t len, int32_t off, void (*cb)(int32_t, void*)) {
    return DVDReadAsyncPrio(fi, dst, len, off, cb, 2);
}
int32_t DVDGetTransferredSize(void* fi) { return (int32_t)getU32(fe9_wptr(fi), CB_TRANSFERRED); }
int32_t DVDGetCommandBlockStatus(const void* cb) { return (int32_t)getU32(fe9_wptr(cb), CB_STATE); }
int32_t DVDGetFileInfoStatus(const void* fi) { return (int32_t)getU32(fe9_wptr(fi), CB_STATE); }
int32_t DVDCancel(void* cb) {
    cb = fe9_wptr(cb);
    auto it = gInFlight.find((uintptr_t)cb);
    if (it != gInFlight.end()) {
        /* as DVDCancelAsync for a waiting / busy block: state CANCELED, the block's callback
           with DVD_RESULT_CANCELED (-3), no completion afterwards */
        Pending* q = it->second;
        gInFlight.erase(it);
        q->canceled = true;
        setU32(cb, CB_STATE, 10);
        if (trace()) fprintf(stderr, "fe9: DVD cancel with a completion pending (%p)\n", cb);
        if (q->cb) q->cb(-3, cb);
        return 0;
    }
    /* finished (END) or never started: the SDK leaves the state as it is */
    return 0;
}
int DVDCancelAll(void) { return 1; }
int DVDCheckDisk(void) { return 1; }
int DVDCheckDiskAsync(void* cb, void (*fn)(int32_t, void*)) {
    if (fn) fe9_irq_post(complete, new Pending{fe9_wptr(cb), 1, fn});
    return 1;
}
void* DVDGetCurrentDiskID(void) { return FE9_WII(0x80000000); }

/* ---- directories (DVDFS.c): DVDDir { u32 entryNum, location, next }, DVDDirEntry
   { u32 entryNum; BOOL isDir; char* name } with a 32-bit name pointer (GameCube layout:
   text_8005B888.c reads it as s32 out[3]) ---- */
int DVDFastOpenDir(int32_t ent, void* dir) {
    loadFst();
    if (ent < 0 || (uint32_t)ent >= gFst.size() || !gFst[(uint32_t)ent].dir) return 0;
    uint32_t* d = (uint32_t*)fe9_wptr(dir);
    d[0] = (uint32_t)ent;
    d[1] = (uint32_t)ent + 1;
    d[2] = gFst[(uint32_t)ent].next;
    return 1;
}
int DVDOpenDir(const char* path, void* dir) {
    int32_t e = DVDConvertPathToEntrynum(path);
    if (trace()) fprintf(stderr, "fe9: DVDOpenDir %s -> %d\n", (const char*)fe9_wptr(path), e);
    return DVDFastOpenDir(e, dir);
}
int DVDReadDir(void* dir, void* dirent) {
    uint32_t* d = (uint32_t*)fe9_wptr(dir);
    uint32_t loc = d[1];
    if (loc <= d[0] || loc >= d[2]) return 0;
    uint32_t* o = (uint32_t*)fe9_wptr(dirent);
    o[0] = loc;
    o[1] = gFst[loc].dir ? 1 : 0;
    o[2] = wname(loc);
    d[1] = gFst[loc].dir ? gFst[loc].next : loc + 1;
    return 1;
}
int DVDCloseDir(void* dir) { (void)dir; return 1; }
void DVDRewindDir(void* dir) {
    uint32_t* d = (uint32_t*)fe9_wptr(dir);
    d[1] = d[0] + 1;
}

} /* extern "C" */
