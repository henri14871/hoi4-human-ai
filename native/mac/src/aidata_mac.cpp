// AI database folders from a pack, loaded by the game's own loaders. macOS counterpart of
// native/src/aidata.cpp; read that file's header for the idea.
//
// Every database wrapper asserts "DB already loaded when loading ", then reads its folder and
// finishes the database:
//   mov rdi,r14 ; mov rsi,rbx ; call <LoadFiles(db, path)>
//   mov rax,[r14] ; mov rdi,r14 ; call [rax+0x18]
// The folder names are built inline by the callers, so every wrapper's LoadFiles call is hooked
// and the folder is checked when it runs. The game uses the system's libc++, so `path` is an
// ordinary std::string.
#include "aidata.h"

#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "hai.h"
#include "patch.h"
#include "prepare.h"
#include "scan.h"

extern "C" void HaiDbThunk();  // thunk.S: r10 = DbHook*, tail-jumps to HaiDbLoad

namespace aidata {

// Folders we add from a pack. Read only by the AI, so they can't desync multiplayer.
// Multiplayer-safe mode: only strategies, which can be scoped to human countries via `allowed`.
static const char* const kScopedFolders[] = {"ai_strategy", "ai_strategy_plans"};
static const char* const kFolders[] = {"ai_strategy", "ai_strategy_plans", "ai_templates", "ai_equipment",
                                       "ai_areas"};
static bool g_scoped = false;

using LoadFiles_t = void (*)(void* db, const std::string* path);
using Mount_t = int (*)(const char* dir, const char* mount_point, int append);

struct DbHook {
    LoadFiles_t original;
};

static std::string g_pack_dir;
static std::string g_mount_root;  // <pack>/.hai: AI folders with the pack's scripted triggers expanded
static Mount_t PhysfsMount = nullptr;
constexpr int kMaxHooks = 192;
static DbHook g_hooks[kMaxHooks];
static int g_nhooks = 0;
static bool g_loaded_any = false;

bool LoadedAny() { return g_loaded_any; }

static bool PackHas(const char* folder) {
    struct stat st;
    return stat((g_pack_dir + "/common/" + folder).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

static bool Wanted(const char* folder) {
    bool ours = false;
    if (g_scoped) for (const char* f : kScopedFolders) ours |= strcmp(folder, f) == 0;
    else for (const char* f : kFolders) ours |= strcmp(folder, f) == 0;
    return ours;
}

static bool MountPack() {
    static int mounted = -1;
    if (mounted >= 0) return mounted == 1;
    std::string root = g_mount_root;
    for (char& c : root)
        if (c == '\\') c = '/';
    mounted = PhysfsMount(root.c_str(), "hai_pack", 1) ? 1 : 0;
    hai::Log("aidata: mount %s as hai_pack/: %s", root.c_str(), mounted ? "ok" : "FAILED");
    return mounted == 1;
}

}  // namespace aidata

extern "C" void HaiDbLoad(void* db, const std::string* path, aidata::DbHook* hook) {
    using namespace aidata;
    hook->original(db, path);  // the game's own files first
    if (!scan::readable(path, sizeof(std::string))) return;
    const char* p = path->c_str();
    const size_t n = path->size();
    if (n < 8 || n > 64 || !scan::readable(p, n + 1) || strncmp(p, "common/", 7) != 0) return;
    const char* folder = p + 7;
    if (!Wanted(folder) || !PackHas(folder) || !MountPack()) return;

    const std::string vpath = std::string("hai_pack/common/") + folder;
    try {
        hook->original(db, &vpath);
        hai::Log("aidata: loaded pack folder %s", vpath.c_str());
        g_loaded_any = true;
    } catch (...) {
        hai::Log("aidata: loading %s failed (exception); the game's own %s is unaffected", vpath.c_str(), folder);
    }
}

namespace aidata {

bool InstallPackLoaders(const std::string& pack_dir, bool patch_it, bool scoped) {
    using scan::img;
    g_scoped = scoped;
    g_pack_dir = pack_dir;
    int wanted = 0;
    for (const char* f : kFolders) wanted += (!scoped || !strcmp(f, kScopedFolders[0]) || !strcmp(f, kScopedFolders[1])) && PackHas(f);
    if (!wanted && patch_it) return true;  // nothing to load: install nothing
    if (wanted)
        g_mount_root = scoped ? prepare::PreparePack(pack_dir, kScopedFolders, 2, true)
                              : prepare::PreparePack(pack_dir, kFolders, (int)(sizeof(kFolders) / sizeof(kFolders[0])));

    // PHYSFS_mount(dir, mount_point, append) is not exported on macOS; it is the small wrapper
    //   test rdi,rdi ; je err ; mov ecx,edx ; mov rdx,rsi ; mov rsi,rdi ; xor edi,edi ; jmp doMount
    auto mount = scan::find(img.text, "48 85 FF 74 ?? 89 D1 48 89 F2 48 89 FE 31 FF E9");
    PhysfsMount = mount.size() == 1 ? reinterpret_cast<Mount_t>(mount[0]) : nullptr;

    std::vector<uint8_t*> sites;
    if (const char* msg = scan::literal("DB already loaded when loading ")) {
        for (uint8_t* ref : scan::xrefs(img.text, msg)) {
            scan::Range after{ref, ref + 0x400 < img.text.end ? ref + 0x400 : img.text.end};
            auto c = scan::find(after, "4C 89 F7 48 89 DE E8 ?? ?? ?? ?? 49 8B 06 4C 89 F7 FF 50 18");
            if (c.empty() || !img.text.contains(scan::rel32(c[0] + 7))) continue;
            bool dup = false;
            for (uint8_t* s : sites) dup |= s == c[0] + 6;
            if (!dup) sites.push_back(c[0] + 6);
        }
    }
    hai::Log("aidata: pack has %d AI folders; %zu database loaders; mount %s", wanted, sites.size(),
             PhysfsMount ? "found" : "MISSING");
    if (!PhysfsMount || sites.size() < 20) return false;
    if (!patch_it) return true;

    int patched = 0;
    for (uint8_t* call : sites) {
        if (g_nhooks >= kMaxHooks) break;
        DbHook& h = g_hooks[g_nhooks];
        h.original = reinterpret_cast<LoadFiles_t>(scan::rel32(call + 1));
        if (!patch::Call(call, patch::Stub(&h, (void*)&HaiDbThunk))) continue;
        ++g_nhooks;
        ++patched;
    }
    hai::Log("aidata: %d database loaders hooked", patched);
    return patched > 0;
}

}  // namespace aidata
