// See panel.h. The game adds its folders (game folder, Documents folder, DLC, mods) to PhysFS with
// PHYSFS_mount(dir, NULL, 0) from a few small wrappers. Each of those calls is pointed at
// HaiMount, which makes the call and, whenever it was the game's install folder, adds the panel
// folder at the lowest priority (append): the panel's file names are its own, so it never hides a
// game or mod file.
//
// Like a mod, the panel adds files under common/ (its scripted GUI and on_action), so the game's
// checksum is not the vanilla one while it is loaded. ingame_panel=0 in human_ai.ini leaves it out.
#include "panel.h"

#include <sys/stat.h>

#include <cstring>

#include "hai.h"
#include "patch.h"
#include "scan.h"

namespace panel {

using Mount_t = int (*)(const char* dir, const char* mount_point, int append);
static Mount_t g_mount = nullptr;
static std::string g_dir;
static bool g_mounted = false;
static bool g_tried = false;

bool Mounted() { return g_mounted; }

}  // namespace panel

// Is dir the game's own install folder (where this library and the panel live)?
static bool IsGameFolder(const char* dir) {
    if (!dir) return false;
    std::string d = dir;
    while (d.size() > 1 && d.back() == '/') d.pop_back();
    return d == hai::Dir();
}

extern "C" int HaiMount(const char* dir, const char* mount_point, int append) {
    using namespace panel;
    int r = g_mount(dir, mount_point, append);
    // The game mounts its install folder first, then later resets PhysFS and mounts everything
    // again (game, Documents, DLC, playset mods). Add the panel after each of those, at the lowest
    // priority; adding a folder that is still mounted does nothing.
    if (r && IsGameFolder(dir)) {
        bool ok = g_mount(g_dir.c_str(), nullptr, 1) != 0;
        if (ok != g_mounted || !g_tried)
            hai::Log("panel: built-in panel %s (%s)", ok ? "loaded" : "could NOT be loaded", g_dir.c_str());
        g_mounted = ok;
        g_tried = true;
    }
    return r;
}

namespace panel {

bool Install(const std::string& panel_dir, bool patch_it) {
    using scan::img;
    struct stat st;
    if (patch_it && (stat((panel_dir + "/interface").c_str(), &st) != 0 || !S_ISDIR(st.st_mode))) {
        hai::Log("panel: %s not found; no built-in panel", panel_dir.c_str());
        return false;
    }
    g_dir = panel_dir;
    // PHYSFS_mount: test rdi,rdi ; je err ; mov ecx,edx ; mov rdx,rsi ; mov rsi,rdi ; xor edi,edi ; jmp doMount
    auto mount = scan::find(img.text, "48 85 FF 74 ?? 89 D1 48 89 F2 48 89 FE 31 FF E9");
    if (mount.size() != 1) {
        hai::Log("panel: PHYSFS_mount not found (%zu matches); no built-in panel", mount.size());
        return false;
    }
    g_mount = reinterpret_cast<Mount_t>(mount[0]);

    // Every direct call or tail-jump to it from the game.
    std::vector<uint8_t*> sites;
    for (uint8_t* c = img.text.begin; c + 5 <= img.text.end; ++c) {
        uint8_t* e8 = static_cast<uint8_t*>(memchr(c, 0xE8, img.text.end - 5 - c));
        uint8_t* e9 = static_cast<uint8_t*>(memchr(c, 0xE9, (e8 ? e8 : img.text.end - 5) - c));
        c = e9 ? e9 : e8;
        if (!c) break;
        int32_t rel;
        memcpy(&rel, c + 1, 4);
        if (c + 5 + rel == mount[0]) sites.push_back(c);
    }
    hai::Log("panel: PHYSFS_mount +%#llx, %zu calls from the game", (long long)(mount[0] - img.base), sites.size());
    if (sites.empty()) return false;
    if (!patch_it) return true;

    void* stub = patch::Stub(nullptr, (void*)&HaiMount);
    int patched = 0;
    for (uint8_t* c : sites) {
        const long long rel = (uint8_t*)stub - (c + 5);
        if (!stub || rel != (int32_t)rel) continue;
        const int32_t r = (int32_t)rel;
        if (patch::Code(c + 1, &r, 4)) ++patched;  // same opcode (call or jmp), new target
    }
    hai::Log("panel: %d of %zu mount calls hooked", patched, sites.size());
    return patched == (int)sites.size();
}

}  // namespace panel
