/* codemod.cpp: code mods (docs/port/MODDING.md).

   <mod>/code/ *.c, *.cpp is built into <mod>/code.dll by build-mod.cmd. The DLL imports the game's
   functions from the executable (hostgen/exports.def, host_link.py) and its data as the fixed
   addresses they have (hostgen/fe9_data.s). Hooks: every game function is compiled with
   -fpatchable-function-entry=14,12 (CMakeLists.txt), twelve free bytes in front of the entry and a
   two-byte nop at it. A hook puts "mov rax, target; jmp rax" into the free bytes and a short jump
   back to them at the entry; the original goes on behind that jump. A second hook of the same
   function gets the first one as its original, so the mod that loads last runs first.

   Windows only; elsewhere a mod with code reports that it cannot run. */
#include "fe9/codemod.h"

#include <dirent.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <map>
#include <string>
#include <vector>

#include "fe9/datamod.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

extern "C" uint32_t fe9_fn_register(void* fn);   /* os_min.cpp */
extern "C" void* fe9_wii2fn(uint32_t wii);

namespace {
struct Loaded {
    Fe9Mod mod;
    void* image = nullptr;
    std::map<std::string, std::string> ini;   /* mod.ini */
};
/* pointers: fe9_mod_setting hands out strings of the entries */
std::vector<Loaded*> gLoaded;
Loaded* gLoading;   /* the mod whose DLL runs its constructors */
std::vector<void (*)(void)> gFrame;

void readIni(Loaded* l) {
    FILE* f = fopen((l->mod.dir + "/mod.ini").c_str(), "rb");
    if (!f) return;
    auto trim = [](const std::string& s) {
        const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    char b[1024];
    while (fgets(b, sizeof b, f)) {
        const std::string s = b;
        const size_t eq = s.find('=');
        if (s[0] == ';' || s[0] == '#' || eq == std::string::npos) continue;
        l->ini[trim(s.substr(0, eq))] = trim(s.substr(eq + 1));
    }
    fclose(f);
}

#ifdef _WIN32
std::wstring wide(const std::string& s) {
    std::wstring w((size_t)MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], (int)w.size());
    w.resize(w.size() - 1);
    for (wchar_t& c : w)
        if (c == L'/') c = L'\\';
    return w;
}
/* the mod the caller belongs to */
Loaded* modOf(const void* code) {
    if (gLoading) return gLoading;
    HMODULE m = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)code, &m))
        for (Loaded* l : gLoaded)
            if (l->image == (void*)m) return l;
    return nullptr;
}

constexpr int kFree = 12;   /* bytes in front of the entry */
bool isNops(const uint8_t* p, int n) {
    /* clang fills with multi-byte nops: 66.. 0F 1F /0 forms, 66 90, 90 */
    while (n > 0) {
        int k = 0;
        while (k < n && p[k] == 0x66) k++;
        if (k < n && p[k] == 0x2E) k++;
        if (k < n && p[k] == 0x90) k++;
        else if (k + 2 < n && p[k] == 0x0F && p[k + 1] == 0x1F) {
            const uint8_t mod = p[k + 2] >> 6, rm = p[k + 2] & 7;
            k += 3 + (rm == 4 ? 1 : 0) + (mod == 1 ? 1 : mod == 2 ? 4 : 0);
        } else return false;
        p += k;
        n -= k;
    }
    return n == 0;
}
#else
Loaded* modOf(const void*) { return gLoading; }
#endif

std::string who(const void* code) {
    Loaded* l = modOf(code);
    return l ? l->mod.id : "a code mod";
}
}  // namespace

extern "C" {
#ifdef _WIN32
#define FE9_MOD_API __declspec(dllexport)
#else
#define FE9_MOD_API
#endif

FE9_MOD_API void fe9_mod_hook(const char* name, void* replacement, void** orig) {
    const std::string mod = who(__builtin_return_address(0));
    *orig = nullptr;
#ifdef _WIN32
    HMODULE exe = GetModuleHandleW(nullptr);
    /* a function with a narrow result is <name>__nr, <name> only widens it (host_link.py) */
    uint8_t* fn = (uint8_t*)GetProcAddress(exe, (std::string(name) + "__nr").c_str());
    if (!fn) fn = (uint8_t*)GetProcAddress(exe, name);
    if (!fn) return fe9_mods_problem(mod + ": there is no game function " + name);
    uint8_t* const pad = fn - kFree;
    const bool hooked = fn[0] == 0xEB && fn[1] == (uint8_t)(-kFree - 2) && pad[0] == 0x48 && pad[1] == 0xB8;
    if (!hooked && !(fn[0] == 0x66 && fn[1] == 0x90 && isNops(pad, kFree)))
        return fe9_mods_problem(mod + ": " + name + " cannot be replaced (it is not one of the game's compiled functions)");
    if (hooked) memcpy(orig, pad + 2, 8);
    else *orig = fn + 2;
    uint8_t jump[kFree] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};   /* mov rax, imm64; jmp rax */
    memcpy(jump + 2, &replacement, 8);
    DWORD old;
    if (!VirtualProtect(pad, kFree + 2, PAGE_EXECUTE_READWRITE, &old)) {
        *orig = nullptr;
        return fe9_mods_problem(mod + ": " + name + " cannot be replaced (Windows error " + std::to_string(GetLastError()) + ")");
    }
    memcpy(pad, jump, kFree);
    fn[0] = 0xEB;
    fn[1] = (uint8_t)(-kFree - 2);
    VirtualProtect(pad, kFree + 2, old, &old);
    FlushInstructionCache(GetCurrentProcess(), pad, kFree + 2);
    fprintf(stderr, "fe9-mods: %s: hooks %s\n", mod.c_str(), name);
#else
    (void)replacement;
    fe9_mods_problem(mod + ": " + name + " cannot be replaced on this system");
#endif
}
FE9_MOD_API uint32_t fe9_mod_callback(void* fn) { return fe9_fn_register(fn); }
FE9_MOD_API void* fe9_mod_function(uint32_t pointer) { return fe9_wii2fn(pointer); }
FE9_MOD_API void fe9_mod_on_frame(void (*fn)(void)) { gFrame.push_back(fn); }
FE9_MOD_API void fe9_mod_log(const char* format, ...) {
    char b[2048];
    va_list ap;
    va_start(ap, format);
    vsnprintf(b, sizeof b, format, ap);
    va_end(ap);
    fprintf(stderr, "fe9-mods: %s: %s\n", who(__builtin_return_address(0)).c_str(), b);
}
FE9_MOD_API const char* fe9_mod_setting(const char* key, const char* otherwise) {
    Loaded* l = modOf(__builtin_return_address(0));
    if (!l) return otherwise;
    auto it = l->ini.find(key);
    return it == l->ini.end() ? otherwise : it->second.c_str();
}
FE9_MOD_API int fe9_mod_setting_int(const char* key, int otherwise) {
    Loaded* l = modOf(__builtin_return_address(0));
    if (!l) return otherwise;
    auto it = l->ini.find(key);
    return it == l->ini.end() ? otherwise : atoi(it->second.c_str());
}
FE9_MOD_API const char* fe9_mod_dir(void) {
    Loaded* l = modOf(__builtin_return_address(0));
    return l ? l->mod.dir.c_str() : "";
}

void fe9_codemods_frame(void) {
    for (auto fn : gFrame) fn();
}
}

void fe9_codemods_load(void) {
    for (const Fe9Mod& m : fe9_mods_enabled()) {
        struct stat st;
        const std::string dll = m.dir + "/code.dll", code = m.dir + "/code";
        const bool built = stat(dll.c_str(), &st) == 0;
        const time_t made = built ? st.st_mtime : 0;
        time_t newest = 0;
        if (DIR* d = opendir(code.c_str())) {
            while (dirent* de = readdir(d)) {
                const char* dot = strrchr(de->d_name, '.');
                if (dot && (!strcasecmp(dot, ".c") || !strcasecmp(dot, ".cpp") || !strcasecmp(dot, ".h")) &&
                    stat((code + "/" + de->d_name).c_str(), &st) == 0 && st.st_mtime > newest)
                    newest = st.st_mtime;
            }
            closedir(d);
        }
        const std::string build = "run build-mod.cmd \"" + m.id + "\"";
        if (!built) {
            if (newest) fe9_mods_problem(m.id + ": the code is not built yet, " + build);
            continue;
        }
        if (newest > made) fe9_mods_problem(m.id + ": the code changed after it was built, " + build);
#ifdef _WIN32
        Loaded* l = new Loaded;
        l->mod = m;
        readIni(l);
        gLoading = l;
        const size_t hooksBefore = fe9_mods_problems().size();
        l->image = (void*)LoadLibraryExW(wide(dll).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        const DWORD e = GetLastError();
        gLoading = nullptr;
        if (l->image) {
            gLoaded.push_back(l);
            fprintf(stderr, "fe9-mods: %s: code loaded, %zu problem(s)\n", m.id.c_str(), fe9_mods_problems().size() - hooksBefore);
        } else {
            fe9_mods_problem(m.id + (e == ERROR_PROC_NOT_FOUND ? ": the code was built for another version of the game, " + build
                                                                : ": code.dll cannot be loaded (Windows error " + std::to_string(e) + "), " + build));
            delete l;
        }
#else
        fe9_mods_problem(m.id + ": code mods run on Windows only");
#endif
    }
}
