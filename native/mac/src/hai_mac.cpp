// human_ai for macOS: let the game's own AI run chosen parts of a human player's country.
//
// Same design as the Windows build (native/src/hai.cpp); read that file's header first. What
// differs here:
//  * The game is an x86-64 Mach-O built with clang (and runs under Rosetta 2 on Apple Silicon),
//    so every signature, the calling convention (System V) and the RTTI (Itanium) are different.
//  * We are loaded as a stand-in for libsteam_api.dylib that re-exports the real one, the
//    counterpart of the version.dll proxy.
//  * Code can only be patched before the game starts running (see patch.h), so everything is
//    found and hooked from the library initializer; a worker thread then only syncs settings.
//  * `human_ai` is one byte inside a struct of debug switches, not a global of its own.
#include "hai.h"

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <string>

#include "aidata.h"
#include "defines.h"
#include "ini.h"
#include "panel.h"
#include "patch.h"
#include "scan.h"

extern "C" void HaiThunk();
extern char** environ;

namespace hai {

// ---------------------------------------------------------------------------
// Logging (game folder/human_ai.log)
// ---------------------------------------------------------------------------
static char g_dir[MAX_PATH];  // folder holding this library, human_ai.ini and human_ai.log
static std::mutex g_log_mutex;

const char* Dir() { return g_dir; }

static std::string InDir(const char* name) { return std::string(g_dir) + "/" + name; }

void Log(const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    FILE* f = fopen(InDir("human_ai.log").c_str(), "a");
    if (!f) return;
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    fprintf(f, "[%02d:%02d:%02d] ", t.tm_hour, t.tm_min, t.tm_sec);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

// ---------------------------------------------------------------------------
// Categories: identical to the Windows build.
// ---------------------------------------------------------------------------
enum Category { kForeign, kInterior, kPolitical, kLand, kAir, kNavy, kVolunteers, kCryptology, kCount };
constexpr unsigned Bit(Category c) { return 1u << c; }

struct ModuleClass {
    const char* rtti;
    unsigned mask;  // module runs for a human country if any of these is handed to the AI
};

static const char* const kCategoryKeys[kCount] = {
    "foreign", "interior", "political", "land", "air", "navy", "volunteers", "cryptology",
};

static const ModuleClass kModuleClasses[] = {
    {"CAIForeignMinister", Bit(kForeign)},
    {"CAIInteriorMinister", Bit(kInterior)},
    {"CAIMilitaryMinister", Bit(kLand) | Bit(kAir) | Bit(kNavy)},
    {"CAIPoliticalMinister", Bit(kPolitical)},
    {"CAIGeneral", Bit(kLand)},
    {"CAIBaseGeneral", Bit(kLand)},
    {"CAIVolunteerGeneral", Bit(kVolunteers)},
    {"CCryptologyAI", Bit(kCryptology)},
};
constexpr int kNumModuleClasses = sizeof(kModuleClasses) / sizeof(kModuleClasses[0]);

// Profiler labels in the base CAIModule implementation of each update slot.
static const char* const kUpdateSlotLabels[] = {
    "Module.Update",       "Module.UpdateAIRoles", "Module.HourlyUpdate", "Module.DailyUpdate",
    "Module.WeeklyUpdate", "Module.MonthlyUpdate", "Module.YearlyUpdate",
};
constexpr int kNumUpdateSlots = sizeof(kUpdateSlotLabels) / sizeof(kUpdateSlotLabels[0]);

// ---------------------------------------------------------------------------
// Config (game folder/human_ai.ini), hot-reloaded.
// ---------------------------------------------------------------------------
static std::atomic<bool> g_enabled{false};
static std::atomic<bool> g_mp_test{false};
static std::atomic<bool> g_pack_defines{true};
static std::atomic<int> g_pack_data{1};  // 0 = off, 1 = all (single-player), 2 = multiplayer-safe
static std::atomic<bool> g_ai_controls[kCount];

static unsigned AIMask() {
    unsigned m = 0;
    for (int c = 0; c < kCount; ++c)
        if (g_ai_controls[c]) m |= Bit((Category)c);
    return m;
}

static const char kDefaultIni[] =
    "; human_ai - hand parts of your country to the game's own AI.\n"
    "; Saved changes are picked up within a second, mid-game.\n"
    ";   1 = the AI runs this for you, 0 = you do.\n"
    "[human_ai]\n"
    "enabled=1\n"
    "foreign=0\n"
    "interior=0\n"
    "political=0\n"
    "land=0\n"
    "air=0\n"
    "navy=0\n"
    "volunteers=0\n"
    "cryptology=0\n"
    "; the Human AI panel inside the game (bottom left of the map). Like a mod, it changes the\n"
    "; game's checksum: set 0 to play multiplayer with people who don't have Human AI.\n"
    "ingame_panel=1\n"
    "; also open the separate Human AI settings window when the game starts\n"
    "launch_app=0\n"
    "; optional AI pack: a folder in human_ai_packs (empty = vanilla AI)\n"
    "ai_pack=\n";

static std::string IniPath() { return InDir("human_ai.ini"); }
static std::string StatusPath() { return InDir("human_ai_status.ini"); }

static std::mutex g_pack_mutex;
static std::string g_pack;  // folder name in human_ai_packs, empty = none

static void LoadConfig() {
    const std::string ini = IniPath();
    g_enabled = ini::GetInt(ini, "human_ai", "enabled", 1) != 0;
    g_mp_test = ini::GetInt(ini, "human_ai", "mp_test", 0) != 0;
    g_pack_defines = ini::GetInt(ini, "human_ai", "pack_defines", 1) != 0;
    g_pack_data = ini::GetInt(ini, "human_ai", "pack_data", 1);
    const std::string pack = ini::GetString(ini, "human_ai", "ai_pack", "");
    {
        std::lock_guard<std::mutex> lock(g_pack_mutex);
        g_pack = pack;
    }
    char line[256] = "config:";
    for (int c = 0; c < kCount; ++c) {
        g_ai_controls[c] = ini::GetInt(ini, "human_ai", kCategoryKeys[c], 0) != 0;
        snprintf(line + strlen(line), sizeof(line) - strlen(line), " %s=%d", kCategoryKeys[c], (int)g_ai_controls[c].load());
    }
    Log("%s enabled=%d ai_pack=%s%s", line, (int)g_enabled.load(), pack.empty() ? "(none)" : pack.c_str(),
        g_mp_test ? " mp_test=1" : "");
}

static long long IniWriteTime() {
    struct stat st;
    if (stat(IniPath().c_str(), &st) != 0) return 0;
    return (long long)st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec;
}

// ---------------------------------------------------------------------------
// Game functions and globals, resolved by signature at startup.
// ---------------------------------------------------------------------------
using GetCountry_t = void* (*)(void* country_ai);
using IsAITag_t = bool (*)(void* gamestate, const void* tag);
using Getter_t = void* (*)(void*);
using GateFn_t = bool (*)(void*);

static volatile uint8_t* g_humanAI = nullptr;  // the `human_ai` console toggle
static void** g_gamestate = nullptr;            // pointer global passed to IsAITag
static IsAITag_t IsAITag = nullptr;             // true = AI-controlled (ignores g_humanAI)
static GetCountry_t CountryAI_GetCountry = nullptr;
static int g_owner_vfunc = 0;                   // module owner vtable offset: -> CCountryAI
static uint8_t* g_gate_fn = nullptr;            // "is AI, or human_ai is on" (CCountryAI::Update's check)
constexpr size_t kCountryTagOffset = 8;         // CCountry: tag handle at +8

static long long Rva(const void* p) { return (const uint8_t*)p - scan::img.base; }

// The console command's handler flips the byte and answers "Human AI is now ON/OFF":
//   lea rdx, [rip+switches] ; movzx esi, byte [rdx+off] ; mov edi, esi ; xor dil, 1 ; mov [rdx+off], dil
static uint8_t* FlagFromConsoleCommand() {
    const char* msg = scan::literal("Human AI is now ON");
    if (!msg) return nullptr;
    uint8_t* found = nullptr;
    for (uint8_t* ref : scan::xrefs(scan::img.text, msg)) {
        scan::Range before{ref - 0x60 > scan::img.text.begin ? ref - 0x60 : scan::img.text.begin, ref};
        for (uint8_t* p : scan::find(before, "48 8D ?? ?? ?? ?? ?? 0F B6 ?? ?? ?? 00 00")) {
            if ((p[2] & 0xC7) != 0x05) continue;  // lea reg, [rip+disp32]
            int32_t off;
            memcpy(&off, p + 10, 4);
            uint8_t* flag = scan::rel32(p + 3) + off;
            if (off <= 0 || off > 0x1000 || !scan::img.data.contains(flag)) continue;
            if (found && found != flag) return nullptr;
            found = flag;
        }
    }
    return found;
}

static bool Resolve() {
    using scan::img;
    uint8_t* flag = FlagFromConsoleCommand();
    if (!flag) {
        Log("resolve: the human_ai console command was not found");
        return false;
    }

    // is_ai trigger, and the engine's own "is AI or human_ai" helper:
    //   lea rax,[rip+gamestate] ; mov rdi,[rax] ; add r,8 ; mov rsi,r ; call IsAITag
    //   lea rcx,[rip+switches] ; cmp byte [rcx+off],0 ; setne cl
    auto hits = scan::find(img.text,
                           "48 8D 05 ?? ?? ?? ?? 48 8B 38 ?? 83 ?? 08 ?? 89 ?? E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 80 B9 "
                           "?? ?? 00 00 00 0F 95 C1");
    int agree = 0;
    for (uint8_t* p : hits) {
        int32_t off;
        memcpy(&off, p + 31, 4);
        if (scan::rel32(p + 25) + off != flag) continue;
        auto gs = reinterpret_cast<void**>(scan::rel32(p + 3));
        auto fn = reinterpret_cast<IsAITag_t>(scan::rel32(p + 18));
        if (agree && (gs != g_gamestate || fn != IsAITag)) {
            Log("resolve: is_ai checks disagree about IsAITag");
            return false;
        }
        g_gamestate = gs;
        IsAITag = fn;
        ++agree;
    }
    if (!agree || !img.data.contains(g_gamestate) || !img.text.contains((void*)IsAITag)) {
        Log("resolve: is_ai trigger signature matched %zu times, %d using the human_ai switch (need 1+)", hits.size(), agree);
        return false;
    }
    g_humanAI = flag;

    // Module updates reach their country with
    //   mov rdi,[module+8] ; mov rax,[rdi] ; call [rax+N] ; mov rdi,rax ; call CCountryAI::GetCountry
    // GetTag has the same shape and callers but ends in `add rax, 8`.
    std::map<uint8_t*, int> targets;
    int owner_vfunc = -1;
    hits = scan::find(img.text, "48 8B 07 FF 50 ?? 48 89 C7 E8");
    for (uint8_t* h : hits) {
        uint8_t* fn = scan::rel32(h + 10);
        if (!img.text.contains(fn)) continue;
        ++targets[fn];
    }
    uint8_t* best = nullptr;
    for (auto& kv : targets) {
        if (kv.second < 20) continue;
        scan::Range body{kv.first, kv.first + 0xA0};
        if (!scan::find(body, "48 83 C0 08").empty()) continue;  // GetTag
        if (scan::find(body, "48 8B 7F 08").empty()) continue;   // must start from [this+8]
        if (best && targets[best] >= kv.second) continue;
        best = kv.first;
    }
    if (!best) {
        Log("resolve: GetCountry signature not found (%zu candidates)", targets.size());
        return false;
    }
    CountryAI_GetCountry = reinterpret_cast<GetCountry_t>(best);
    for (uint8_t* h : hits) {
        if (scan::rel32(h + 10) != best) continue;
        if (owner_vfunc >= 0 && owner_vfunc != h[5]) {
            Log("resolve: module owner accessor is ambiguous (%#x / %#x)", owner_vfunc, h[5]);
            return false;
        }
        owner_vfunc = h[5];
    }
    g_owner_vfunc = owner_vfunc;
    Log("resolve: g_humanAI=+%#llx gamestate=+%#llx IsAITag=+%#llx GetCountry=+%#llx (%d callers, owner vfunc %#x)",
        Rva((void*)g_humanAI), Rva(g_gamestate), Rva((void*)IsAITag), Rva((void*)CountryAI_GetCountry), targets[best],
        g_owner_vfunc);
    return true;
}

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------
enum HookKind { kModuleHook, kPostHook };

struct HookCtx {
    void* original;   // must stay first: HaiThunk jumps through [r10]
    unsigned mask;    // categories that let this run for a human country
    ptrdiff_t adjust; // the hooked function's rdi is module + adjust
    int slot;         // vtable slot, or -1 for a call-site hook
    const char* name;
    std::atomic<bool> logged;
    std::atomic<bool> logged_human;  // first call for a human country (the case that matters)
    HookKind kind;
};

static HookCtx g_hooks[kNumModuleClasses][kNumUpdateSlots];

static void MaskNames(unsigned mask, char* out, size_t n) {
    out[0] = 0;
    for (int c = 0; c < kCount; ++c)
        if (mask & Bit((Category)c))
            snprintf(out + strlen(out), n - strlen(out), "%s%s", out[0] ? "|" : "", kCategoryKeys[c]);
}
static std::atomic<bool> g_chain_bad{false};  // owner/AI/country chain did not look right: stand down
static std::atomic<int> g_module_hook_count{0};
static std::atomic<int> g_site_hook_count{0};

static Getter_t VFunc(void* obj, int offset) {
    return reinterpret_cast<Getter_t*>(*reinterpret_cast<void***>(obj))[offset / 8];
}

// A polymorphic object of the game whose vtable slot at `offset` can be called.
static bool Callable(void* obj, int offset) {
    if (!scan::readable(obj, 8)) return false;
    void** vt = *reinterpret_cast<void***>(obj);
    if (!scan::img.dconst.contains(vt) || !scan::img.dconst.contains(vt + offset / 8)) return false;
    return scan::img.text.contains(vt[offset / 8]);
}

// Find module -> CCountry. Every step is checked so a layout change fails open.
static void* ModuleCountry(void* module, bool verbose) {
    if (!scan::readable((uint8_t*)module + 8, 8)) return nullptr;
    void* owner = *reinterpret_cast<void**>((uint8_t*)module + 8);
    if (!owner) return nullptr;
    if (!Callable(owner, g_owner_vfunc)) {
        if (!g_chain_bad.exchange(true)) Log("chain: module owner is not an object; leaving all modules to vanilla");
        return nullptr;
    }
    void* country_ai = VFunc(owner, g_owner_vfunc)(owner);
    if (!country_ai) return nullptr;
    const char* ai_cls = scan::class_name(country_ai);
    if (verbose) {
        const char* m = scan::class_name(module);
        const char* o = scan::class_name(owner);
        Log("  chain: module=%s owner=%s ai=%s", m ? m : "?", o ? o : "?", ai_cls ? ai_cls : "?");
    }
    if (!ai_cls || strcmp(ai_cls, "CCountryAI") != 0) {
        if (!g_chain_bad.exchange(true))
            Log("chain: expected CCountryAI, got %s; leaving all modules to vanilla", ai_cls ? ai_cls : "?");
        return nullptr;
    }
    return CountryAI_GetCountry(country_ai);
}

// ---------------------------------------------------------------------------
// Multiplayer: see the long comment in native/src/hai.cpp. The one mechanical difference is
// how a client is made to run its AI tick: Windows rewrites the scheduler's `je` while playing;
// here code can't change after startup, so the scheduler's "command context" lookup is hooked
// instead and answers with a stand-in whose "runs the AI" byte is set while we force the tick.
// ---------------------------------------------------------------------------
enum Role { kRoleNone, kRoleSingle, kRoleHost, kRoleClient };
static const char* const kRoleNames[] = {"none", "single-player", "host", "client"};

static void** g_session = nullptr;       // global session pointer
static int g_ctx_vfunc = 0;              // session vtable offset: command context
static int g_player_vfunc = 0;           // session vtable offset: pointer to the local player's tag
static int g_runs_ai_offset = 0;         // command context: "this machine runs the AI" byte
static std::atomic<int> g_server_offset{-1};  // command context: CServer subclass (found at run time)
static GateFn_t g_gate_orig = nullptr;   // "is AI or human_ai" check in CCountryAI::Update
static Getter_t PostingCountry = nullptr;
static bool g_mp_ready = false;

static std::atomic<int> g_role{kRoleNone};
static std::atomic<bool> g_status_stale{false};  // the role changed: rewrite the status file
static std::atomic<int> g_mine_tag{0};  // local player's country tag (0 = none)
static std::atomic<int> g_dropped{0};
static std::atomic<bool> g_forcing{false};  // client: we are forcing ai_update for our own country

static int CountryTag(void* country) {
    return *reinterpret_cast<int32_t*>((uint8_t*)country + kCountryTagOffset);
}

static bool TestMode() { return g_mp_ready && g_mp_test && g_role == kRoleSingle; }

static bool IsMine(void* country) {
    if (!country) return false;
    // Single-player has no player tag; the human country is the one that isn't AI.
    if (TestMode()) return !IsAITag(*g_gamestate, (uint8_t*)country + kCountryTagOffset);
    int tag = g_mine_tag;
    return tag != 0 && CountryTag(country) == tag;
}

static int ServerRole(void* server) {
    const char* n = server ? scan::class_name(server) : nullptr;
    if (!n) return kRoleNone;
    if (!strcmp(n, "CProxyServer")) return kRoleClient;
    if (!strcmp(n, "CNetworkServer") || !strcmp(n, "CDedicatedServer")) return kRoleHost;
    if (!strcmp(n, "CDummyServer")) return kRoleSingle;
    return kRoleNone;
}

// Called from our own thread every 250 ms.
static void UpdateRole() {
    // Without the multiplayer hooks we can't tell; behave as single-player did before.
    int role = g_session ? kRoleNone : kRoleSingle;
    int tag = 0;
    void* s = (g_session && scan::readable(g_session, 8)) ? *g_session : nullptr;
    if (s && Callable(s, g_ctx_vfunc) && Callable(s, g_player_vfunc)) {
        void* ctx = VFunc(s, g_ctx_vfunc)(s);
        if (ctx) {
            int off = g_server_offset;
            if (off >= 0) {
                if (scan::readable((uint8_t*)ctx + off, 8)) role = ServerRole(*reinterpret_cast<void**>((uint8_t*)ctx + off));
            } else {
                // The context holds a pointer to its server; which field is not worth a signature.
                for (off = 0; off < 0x100 && role == kRoleNone; off += 8) {
                    if (!scan::readable((uint8_t*)ctx + off, 8)) break;
                    role = ServerRole(*reinterpret_cast<void**>((uint8_t*)ctx + off));
                    if (role != kRoleNone) {
                        g_server_offset = off;
                        Log("session: server object at context +%#x", off);
                    }
                }
            }
        }
        auto* t = reinterpret_cast<int32_t*>(VFunc(s, g_player_vfunc)(s));
        if (t && scan::readable(t, 4)) tag = *t;
    }
    if (g_role.exchange(role) != role || g_mine_tag.exchange(tag) != tag) {
        Log("session: %s, player tag %d", kRoleNames[role], tag);
        g_status_stale = true;
    }
}

static bool Multiplayer() {
    int r = g_role;
    return g_mp_ready && (r == kRoleHost || r == kRoleClient || TestMode());
}

}  // namespace hai

using namespace hai;

// Replaces the "is AI (or human_ai)" call at the top of CCountryAI::Update.
extern "C" bool HaiCountryGate(void* country) {
    bool orig = g_gate_orig(country);
    if (!g_enabled || g_chain_bad || !Multiplayer() || !AIMask()) return orig;
    if (IsMine(country)) return true;
    // Other countries: exactly the game's answer, except while we force the AI tick on a
    // client, where nobody else's AI may run.
    return g_forcing ? false : orig;
}

// Strategy updates skip human countries. In multiplayer-safe pack mode, let our own country
// through on this machine so its AI gets strategies, including the pack's.
static GateFn_t g_strategy_gate_orig = nullptr;
extern "C" bool HaiStrategyGate(void* country) {
    if (g_strategy_gate_orig(country)) return true;
    return g_enabled && !g_chain_bad && g_pack_data == 2 && aidata::LoadedAny() && Multiplayer() && AIMask() &&
           IsMine(country);
}

// Replaces the scheduler's `session->CommandContext()` lookup, whose only use there is
//   if (context->runs_ai) ai_update(...)
// On a client the AI normally never runs; while we need it, answer with a stand-in that says yes.
extern "C" void* HaiSchedulerContext(void* session) {
    void* ctx = VFunc(session, g_ctx_vfunc)(session);
    if (!g_forcing) return ctx;
    static uint8_t yes[256];
    yes[g_runs_ai_offset] = 1;
    return yes;
}

namespace hai {

static void SyncScheduler() {
    g_forcing = g_mp_ready && g_enabled && !g_chain_bad && g_role == kRoleClient && g_mine_tag != 0 && AIMask();
}

static bool ShouldPost(void* cmd, void* posting) {
    if (!g_enabled || !g_mp_ready || !(g_forcing || TestMode())) return true;
    void* country = PostingCountry(posting);
    const char* cls = scan::class_name(cmd);
    if (TestMode()) {
        if (!IsMine(country)) return true;
        if (g_dropped++ < 20) Log("mp test: dropped own AI command %s", cls ? cls : "?");
        return false;
    }
    if (IsMine(country)) return true;
    if (g_dropped++ < 20) Log("mp: dropped AI command %s for another country (%p)", cls ? cls : "?", country);
    return false;
}

}  // namespace hai

extern "C" bool HaiShouldRun(void* self, HookCtx* ctx, void* arg2) {
    if (ctx->kind == kPostHook) return ShouldPost(self, arg2);
    if (!g_enabled || g_chain_bad) return true;
    bool first = !ctx->logged.exchange(true);
    void* country = ModuleCountry((uint8_t*)self - ctx->adjust, first);
    if (!country) return true;
    bool ai_country = IsAITag(*g_gamestate, (uint8_t*)country + kCountryTagOffset);
    bool run;
    if (Multiplayer() && AIMask()) {
        if (IsMine(country)) run = (AIMask() & ctx->mask) != 0;
        else run = g_forcing ? false : true;  // others: the game's own behaviour, unless we force the client tick
    } else if (Multiplayer()) {
        run = true;  // nothing handed to the AI: stay out of the way entirely
    } else {
        run = ai_country || (AIMask() & ctx->mask);
    }
    if (!ai_country && !ctx->logged_human.exchange(true)) first = true;
    if (first) {
        char cats[96];
        MaskNames(ctx->mask, cats, sizeof(cats));
        Log("first call %s slot %d (%s): %s%s ai_country=%d mine=%d run=%d", ctx->name, ctx->slot, cats,
            kRoleNames[g_role.load()], TestMode() ? " (mp test)" : "", ai_country, IsMine(country), run);
    }
    return run;
}

namespace hai {

static void* MakeStub(HookCtx* ctx) { return patch::Stub(ctx, (void*)&HaiThunk); }

static bool InstallHooks(bool patch_it = true) {
    void** base = scan::vtable("CAIModule");
    if (!base) {
        Log("hooks: CAIModule vtable not found");
        return false;
    }
    int slot_index[kNumUpdateSlots];
    for (int u = 0; u < kNumUpdateSlots; ++u) {
        slot_index[u] = -1;
        for (int i = 0; i < 32 && scan::img.text.contains(base[i]); ++i) {
            if (scan::references_string((const uint8_t*)base[i], 0x40, kUpdateSlotLabels[u])) {
                slot_index[u] = i;
                break;
            }
        }
        Log("hooks: %s = slot %d", kUpdateSlotLabels[u], slot_index[u]);
    }

    int installed = 0;
    for (int c = 0; c < kNumModuleClasses; ++c) {
        void** vt = scan::vtable(kModuleClasses[c].rtti);
        if (!vt) {
            Log("hooks: %s vtable not found, skipped", kModuleClasses[c].rtti);
            continue;
        }
        for (int u = 0; u < kNumUpdateSlots; ++u) {
            if (slot_index[u] < 0) continue;
            HookCtx& h = g_hooks[c][u];
            h.original = vt[slot_index[u]];
            h.mask = kModuleClasses[c].mask;
            h.adjust = 0;
            h.slot = slot_index[u];
            h.name = kModuleClasses[c].rtti;
            if (!patch_it) {
                ++installed;
                continue;
            }
            void* stub = MakeStub(&h);
            if (stub && patch::Slot(&vt[slot_index[u]], stub)) ++installed;
        }
    }
    Log("hooks: %d slots %s", installed, patch_it ? "patched" : "found (dry run)");
    g_module_hook_count = installed;
    return installed > 0;
}

// CAIMilitaryMinister's theatre update (called from its Hourly and Daily updates, rbx = minister)
// runs the air and naval sub-AIs back to back:
//   +0   lea r15,[rbx+AIR] ; mov rsi,[rbx+?] ; mov rdi,r15 ; mov rdx,rax
//   +20  call air_bases(air)                 (air base access)
//   +25  mov rsi,[rbx+?] ; mov rdi,r15 ; mov rdx,r14
//   +38  call air_plan(air)                  (mission planning, interceptor reserve)
//   +46  call ?(this)  +54 call air_scores(this)  +62 call ?(this)  +70 call air_scores2(this)
//   +75  lea r14,[rbx+NAVY] ; mov rdi,r14
//   +85  call naval_objectives(navy)         (naval goals, home bases)
//   +93  call naval_ready(navy) -> bool      (false skips the whole naval block)
//   +98  test al,al
// Air calls return nothing; a skipped naval_ready returns false, so skipping is safe.
struct CallSite {
    int call_offset;   // offset of the E8 in the signature match
    int adjust_disp;   // offset of the lea disp32 giving the sub-object, or -1 for rdi = this
    Category cat;
    const char* name;
};
static const CallSite kTheatreSites[] = {
    {20, 3, kAir, "air: bases"},           {38, 3, kAir, "air: mission plan"},
    {54, -1, kAir, "air: mission scores"}, {70, -1, kAir, "air: mission scores 2"},
    {85, 78, kNavy, "navy: objectives"},   {93, 78, kNavy, "navy: fleet block"},
};
constexpr int kNumTheatreSites = sizeof(kTheatreSites) / sizeof(kTheatreSites[0]);
static HookCtx g_site_hooks[kNumTheatreSites];

static bool InstallTheatreHooks(bool patch_it) {
    auto hits = scan::find(scan::img.text,
        "4C 8D BB ?? ?? ?? ?? 48 8B B3 ?? ?? ?? ?? 4C 89 FF 48 89 C2 E8 ?? ?? ?? ?? "
        "48 8B B3 ?? ?? ?? ?? 4C 89 FF 4C 89 F2 E8 ?? ?? ?? ?? "
        "48 89 DF E8 ?? ?? ?? ?? 48 89 DF E8 ?? ?? ?? ?? 48 89 DF E8 ?? ?? ?? ?? 48 89 DF E8 ?? ?? ?? ?? "
        "4C 8D B3 ?? ?? ?? ?? 4C 89 F7 E8 ?? ?? ?? ?? 4C 89 F7 E8 ?? ?? ?? ?? 84 C0");
    if (hits.size() != 1) {
        Log("theatre: signature matched %zu times (need 1); air and navy follow land", hits.size());
        return false;
    }
    uint8_t* p = hits[0];
    int done = 0;
    for (int i = 0; i < kNumTheatreSites; ++i) {
        const CallSite& s = kTheatreSites[i];
        uint8_t* call = p + s.call_offset;
        HookCtx& h = g_site_hooks[i];
        h.original = scan::rel32(call + 1);
        h.mask = Bit(s.cat);
        int32_t disp = 0;
        if (s.adjust_disp >= 0) memcpy(&disp, p + s.adjust_disp, 4);
        h.adjust = disp;
        h.slot = -1;
        h.name = s.name;
        Log("theatre: %-22s call +%#llx -> +%#llx (rdi = minister + %#llx)", s.name, Rva(call), Rva(h.original),
            (long long)h.adjust);
        if (!patch_it) {
            ++done;
            continue;
        }
        if (patch::Call(call, MakeStub(&h))) ++done;
    }
    Log("theatre: %d/%d call sites %s", done, kNumTheatreSites, patch_it ? "patched" : "found (dry run)");
    g_site_hook_count = done;
    return done == kNumTheatreSites;
}

// ---------------------------------------------------------------------------
// Status for the settings window (human_ai_status.ini, next to the library).
// ---------------------------------------------------------------------------
static bool g_theatre_ready = false;  // air and navy can be handed over separately from land
static bool g_defines_ready = false;  // AI packs can be applied

static void WriteStatus(const char* state) {
    const std::string path = StatusPath();
    ini::Set(path, "status", "version", HAI_VERSION);
    ini::Set(path, "status", "state", state);  // active | unsupported | stood_down
    ini::Set(path, "status", "pid", std::to_string((long)getpid()));
    ini::Set(path, "status", "module_hooks", std::to_string(g_module_hook_count.load()));
    ini::Set(path, "status", "site_hooks", std::to_string(g_site_hook_count.load()));
    ini::Set(path, "status", "engine_flag", (g_humanAI && *g_humanAI) ? "1" : "0");
    // Optional parts that this game version may not support (the window explains each one).
    ini::Set(path, "status", "air_navy_split", g_theatre_ready ? "1" : "0");
    ini::Set(path, "status", "multiplayer", g_mp_ready ? "1" : "0");
    ini::Set(path, "status", "packs", g_defines_ready ? "1" : "0");
    ini::Set(path, "status", "ingame_panel", panel::Mounted() ? "1" : "0");
    ini::Set(path, "status", "role", kRoleNames[g_role.load()]);
}

// ---------------------------------------------------------------------------
// AI packs (optional add-on): see defines.h and aidata.h.
// ---------------------------------------------------------------------------
static void WritePackStatus(const std::string& pack, const defines::ApplyResult& r) {
    const std::string path = StatusPath();
    ini::Set(path, "pack", "name", pack);
    ini::Set(path, "pack", "applied", std::to_string(r.applied));
    ini::Set(path, "pack", "skipped", std::to_string(r.skipped));
    ini::Set(path, "pack", "ignored", std::to_string(r.ignored));
}

static void SyncPack(int role) {
    static std::string applied;
    static bool in_game = false;
    static bool applied_mp = false;
    if (!g_defines_ready) return;
    std::string want;
    {
        std::lock_guard<std::mutex> lock(g_pack_mutex);
        want = g_pack;
    }
    if (!g_pack_defines) want.clear();  // pack_defines=0: keep the game's own AI defines

    // A pack's AI strategies are part of the synced game state, so having loaded them at launch
    // desyncs any multiplayer game. They can't be unloaded: warn.
    static bool warned = false;
    bool mp_risk = (role == kRoleHost || role == kRoleClient) && aidata::LoadedAny() && g_pack_data == 1;
    if (mp_risk != warned) {
        warned = mp_risk;
        ini::Set(StatusPath(), "pack", "mp_warning", mp_risk ? "1" : "0");
        if (mp_risk)
            Log("WARNING: the AI pack's strategies/templates are loaded and this is a multiplayer game: it will desync. "
                "Untick them in the window (pack_data=0) and restart the game before playing online.");
    }
    bool game = role != kRoleNone;
    bool mp = Multiplayer();  // includes mp_test
    if (game == in_game && want == applied && (!game || mp == applied_mp)) return;
    if (!game) {  // only apply inside a game; the game reads its defines at startup
        in_game = false;
        return;
    }
    in_game = true;
    applied = want;
    applied_mp = mp;
    if (want.empty()) {
        defines::Restore();
        WritePackStatus("", {});
        return;
    }
    defines::ApplyResult r = defines::ApplyPack(InDir("human_ai_packs/") + want, mp);
    Log("pack '%s'%s: %d AI defines applied (%d arrays), %d skipped as multiplayer-unsafe, %d not in this game "
        "version, %d gameplay defines ignored, %d arrays not applicable",
        want.c_str(), mp ? " (multiplayer)" : "", r.applied, r.arrays, r.mp_unsafe, r.skipped, r.ignored, r.tables);
    WritePackStatus(want, r);
}

static HookCtx g_post_hooks[2];

static bool InstallMultiplayerHooks(bool patch_it) {
    using scan::img;
    // Scheduler: if (session->CommandContext()->runs_ai) ai_update(...)
    //   lea rax,[rip+session] ; mov rdi,[rax] ; mov rax,[rdi] ; call [rax+ctx] ; cmp byte [rax+runs_ai],0 ; je
    //   lea rsi,[rbp-?] ; mov rdi,rbx ; call ai_update
    auto hits = scan::find(img.text, "48 8D 05 ?? ?? ?? ?? 48 8B 38 48 8B 07 FF 90 ?? ?? 00 00 80 78 ?? 00 74 ?? 48 8D 75 ?? 48 "
                                     "89 DF E8");
    if (hits.size() != 1) {
        Log("mp: scheduler signature matched %zu times; multiplayer support off", hits.size());
        return false;
    }
    uint8_t* p = hits[0];
    g_session = reinterpret_cast<void**>(scan::rel32(p + 3));
    memcpy(&g_ctx_vfunc, p + 15, 4);
    g_runs_ai_offset = p[21];
    uint8_t* sched_call = p + 13;  // FF 90 <ctx vfunc>: 6 bytes

    // Local player's tag: `mov rdi,[session] ; mov rax,[rdi] ; call [rax+X]` whose result is then read
    // as a dword (`mov r32,[rax]`). The game does this in many places; all must agree.
    for (uint8_t* h : scan::find(img.text, "48 8B 07 FF 90 ?? ?? 00 00")) {
        const uint8_t* after = h + 9;
        if (*after == 0x44) ++after;                                 // REX.R: destination r8d-r15d
        if (after[0] != 0x8B || (after[1] & 0xC7) != 0x00) continue;  // mov r32, [rax]
        // ...and the session came from the global: lea r,[rip+session] ; mov rdi,[r]
        const uint8_t* lea = h - 10;
        if ((lea[0] != 0x48 && lea[0] != 0x4C) || lea[1] != 0x8D || (lea[2] & 0xC7) != 0x05) continue;
        if (scan::rel32(const_cast<uint8_t*>(lea) + 3) != (uint8_t*)g_session) continue;
        int off;
        memcpy(&off, h + 5, 4);
        if (g_player_vfunc && off != g_player_vfunc) {
            Log("mp: player-tag lookup is ambiguous; multiplayer support off");
            return false;
        }
        g_player_vfunc = off;
    }

    // AI command posting: the functions asserting IsCommandsAllowed take (cmd, posting country)
    // and convert it with `mov rdi,rsi ; call <PostingCountry>`.
    uint8_t* post_fn[2] = {};
    int n_post = 0;
    if (const char* s = scan::literal("PostingCountry.GetCountry().GetAI()->IsCommandsAllowed()")) {
        for (uint8_t* ref : scan::xrefs(img.text, s)) {
            uint8_t* f = scan::func_start(ref);
            if (!f) continue;
            auto conv = scan::find(scan::Range{f, f + 0x40}, "48 89 F7 E8");
            if (conv.empty()) continue;
            auto pc = reinterpret_cast<Getter_t>(scan::rel32(conv[0] + 4));
            if (PostingCountry && pc != PostingCountry) continue;
            PostingCountry = pc;
            bool dup = false;
            for (int i = 0; i < n_post; ++i) dup |= post_fn[i] == f;
            if (!dup && n_post < 2) post_fn[n_post++] = f;
        }
    }

    // CCountryAI::Update: cmp dword [country+?],0 ; jle ; mov rdi,country ; call <IsAI or human_ai>
    uint8_t* gate_call = nullptr;
    if (void** vt = scan::vtable("CCountryAI")) {
        for (int i = 0; i < 16 && !gate_call && img.text.contains(vt[i]); ++i) {
            uint8_t* f = (uint8_t*)vt[i];
            for (uint8_t* c : scan::find(scan::Range{f, f + 0x100}, "83 B8 ?? ?? 00 00 00 0F 8E ?? ?? ?? ?? ?? 89 ?? E8")) {
                if (scan::rel32(c + 17) == g_gate_fn) gate_call = c + 16;
            }
        }
    }

    if (!g_player_vfunc || !PostingCountry || n_post == 0 || !gate_call) {
        Log("mp: missing pieces (player %d, posters %d, gate %p); multiplayer support off", g_player_vfunc, n_post,
            (void*)gate_call);
        return false;
    }
    g_gate_orig = reinterpret_cast<GateFn_t>(g_gate_fn);
    Log("mp: session=+%#llx ctx vfunc %#x, runs-AI byte +%#x, player vfunc %#x, scheduler +%#llx, gate +%#llx -> +%#llx",
        Rva(g_session), g_ctx_vfunc, g_runs_ai_offset, g_player_vfunc, Rva(sched_call), Rva(gate_call), Rva(g_gate_fn));

    // Every direct call to the AI posters goes through one stub each.
    int sites = 0, patched = 0;
    for (int i = 0; i < n_post; ++i) {
        HookCtx& h = g_post_hooks[i];
        h.original = post_fn[i];
        h.kind = kPostHook;
        h.name = "ai post";
        h.slot = -1;
        void* stub = patch_it ? MakeStub(&h) : nullptr;
        for (uint8_t* c = img.text.begin; c + 5 <= img.text.end; ++c) {
            c = static_cast<uint8_t*>(memchr(c, 0xE8, img.text.end - 5 - c));
            if (!c) break;
            int32_t rel;
            memcpy(&rel, c + 1, 4);
            if (c + 5 + rel != post_fn[i]) continue;
            ++sites;
            if (patch_it && patch::Call(c, stub)) ++patched;
        }
        Log("mp: AI poster +%#llx", Rva(post_fn[i]));
    }
    if (patch_it && patched != sites) Log("mp: only %d of %d AI post calls patched", patched, sites);
    if (patch_it) {
        // call [rax+ctx] (6 bytes) -> call stub ; nop
        void* stub = patch::Stub(nullptr, (void*)&HaiSchedulerContext);
        uint8_t code[6] = {0xE8, 0, 0, 0, 0, 0x90};
        long long rel = (uint8_t*)stub - (sched_call + 5);
        int32_t r = (int32_t)rel;
        memcpy(code + 1, &r, 4);
        if (!stub || rel != r || !patch::Call(gate_call, patch::Stub(nullptr, (void*)&HaiCountryGate)) ||
            !patch::Code(sched_call, code, sizeof(code))) {
            Log("mp: could not patch the country gate or the scheduler; multiplayer support off");
            return false;
        }
    }
    Log("mp: %d AI post call sites %s, country gate and scheduler %s", sites, patch_it ? "patched" : "found (dry run)",
        patch_it ? "patched" : "found");

    // Strategy update skip for human countries:
    //   mov rdi,country ; call <IsAIControlled> ; test al,al ; jne ; lea rax,[switches] ; cmp byte [rax+off],0 ; jne
    //   mov dword [rbx+X],1
    for (uint8_t* h : scan::find(img.text, "?? 89 ?? E8 ?? ?? ?? ?? 84 C0 75 ?? 48 8D 05 ?? ?? ?? ?? 80 B8 ?? ?? 00 00 00 75 ?? C7 "
                                           "83 ?? ?? 00 00 01 00 00 00")) {
        int32_t off;
        memcpy(&off, h + 21, 4);
        if (scan::rel32(h + 15) + off != g_humanAI) continue;
        g_strategy_gate_orig = reinterpret_cast<GateFn_t>(scan::rel32(h + 4));
        bool ok = !patch_it || patch::Call(h + 3, patch::Stub(nullptr, (void*)&HaiStrategyGate));
        Log("mp: strategy gate +%#llx %s", Rva(h + 3), ok ? (patch_it ? "patched" : "found") : "NOT patched");
        if (!ok) g_strategy_gate_orig = nullptr;
        break;
    }
    g_mp_ready = patch_it;
    return true;
}

// The engine's own "is AI, or human_ai is on" helper: the is_ai-shaped check that is a function
// of its own (the other one is the is_ai trigger).
static void FindGateFunction() {
    for (uint8_t* p : scan::find(scan::img.text, "48 8D 05 ?? ?? ?? ?? 48 8B 38 ?? 83 ?? 08 ?? 89 ?? E8 ?? ?? ?? ?? 48 8D 0D ?? ?? "
                                                 "?? ?? 80 B9 ?? ?? 00 00 00 0F 95 C1 08 C8")) {  // ...or al, cl
        int32_t off;
        memcpy(&off, p + 31, 4);
        if (scan::rel32(p + 25) + off != g_humanAI) continue;
        g_gate_fn = scan::func_start(p);
    }
}

// Keep the engine's human_ai switch in step with the config: on only while at
// least one category is handed to the AI, and never in multiplayer (it desyncs).
static void SyncHumanAIFlag() {
    int role = g_role;
    bool single = (role == kRoleSingle && !TestMode()) || (!g_mp_ready && role != kRoleNone);
    uint8_t want = (single && g_enabled && !g_chain_bad && AIMask()) ? 1 : 0;
    if (*g_humanAI != want) {
        *g_humanAI = want;
        Log("human_ai engine flag -> %d", want);
        WriteStatus(g_chain_bad ? "stood_down" : "active");
    }
}

// Open the settings window (HumanAI.app next to the library) behind the game. It watches
// our pid and closes when the game exits; opening it twice just brings up the one copy.
static void LaunchApp() {
    if (!ini::GetInt(IniPath(), "human_ai", "launch_app", 0)) return;
    const std::string app = InDir("HumanAI.app");
    struct stat st;
    if (stat(app.c_str(), &st) != 0) {
        Log("app: %s not found, not launched", app.c_str());
        return;
    }
    const std::string pid = std::to_string((long)getpid());
    const char* argv[] = {"/usr/bin/open", "-g", "-a", app.c_str(), "--args", "--pid", pid.c_str(), nullptr};
    pid_t child = 0;
    int err = posix_spawn(&child, argv[0], nullptr, nullptr, const_cast<char* const*>(argv), environ);
    if (err) Log("app: launch failed (error %d)", err);
    else Log("app: launched");
}

// ---------------------------------------------------------------------------
// In-game panel (the Workshop mod in workshop/): its buttons log "HAI_CMD <key> <0|1>" to
// logs/game.log, which we tail. Same as Windows.
// ---------------------------------------------------------------------------
struct LogTail {
    std::string path;
    long long pos = -1;  // -1: not opened yet; start at the current end
    std::string partial;
};

static std::string GameLogPath() {
    const char* home = getenv("HOME");
    if (!home || !*home) return "";
    return std::string(home) + "/Documents/Paradox Interactive/Hearts of Iron IV/logs/game.log";
}

static void SetFromPanel(int c, bool ai) {
    if (g_ai_controls[c] == ai) return;
    g_ai_controls[c] = ai;
    ini::Set(IniPath(), "human_ai", kCategoryKeys[c], ai ? "1" : "0");
    Log("panel: %s -> %s", kCategoryKeys[c], ai ? "AI" : "player");
}

static void HandleLogLine(const char* line) {
    const char* p = strstr(line, "HAI_CMD ");
    if (!p) return;
    char key[32];
    int value;
    if (sscanf(p + 8, "%31s %d", key, &value) != 2) return;
    for (int c = 0; c < kCount; ++c)
        if (!strcmp(key, kCategoryKeys[c])) SetFromPanel(c, value != 0);
}

static void PollGameLog(LogTail& t) {
    struct stat st;
    if (stat(t.path.c_str(), &st) != 0) return;
    if (t.pos < 0) t.pos = st.st_size;  // ignore the previous session's lines
    if (st.st_size < t.pos) {           // the game truncated it for a new session
        t.pos = 0;
        t.partial.clear();
    }
    if (st.st_size == t.pos) return;
    FILE* f = fopen(t.path.c_str(), "rb");
    if (!f) return;
    if (fseeko(f, t.pos, SEEK_SET) == 0) {
        char buf[64 * 1024];
        size_t got;
        while ((got = fread(buf, 1, sizeof(buf), f)) > 0) {
            t.pos += (long long)got;
            t.partial.append(buf, got);
        }
    }
    fclose(f);
    size_t start = 0, nl;
    while ((nl = t.partial.find('\n', start)) != std::string::npos) {
        t.partial[nl] = 0;
        HandleLogLine(t.partial.c_str() + start);
        start = nl + 1;
    }
    t.partial.erase(0, start);
}

static std::atomic<bool> g_resolved{false};

static void* Worker(void*) {
    pthread_setname_np("human_ai");
    usleep(500 * 1000);
    WriteStatus(g_resolved ? "active" : "unsupported");
    LaunchApp();  // also when unsupported, so the window can say so
    if (!g_resolved) return nullptr;

    LogTail game_log;
    game_log.path = GameLogPath();
    if (game_log.path.empty()) Log("panel: home folder not found; in-game panel disabled");
    else Log("panel: watching %s", game_log.path.c_str());

    long long last = IniWriteTime();
    for (int tick = 0;; ++tick) {
        if (!game_log.path.empty()) PollGameLog(game_log);
        UpdateRole();
        SyncHumanAIFlag();
        SyncScheduler();
        SyncPack(g_role);
        if (g_status_stale.exchange(false)) WriteStatus(g_chain_bad ? "stood_down" : "active");
        usleep(250 * 1000);
        if (tick % 4) continue;
        long long now = IniWriteTime();
        if (now != last) {
            last = now;
            LoadConfig();
        }
    }
    return nullptr;
}

static std::string PackToLoad() {
    std::lock_guard<std::mutex> lock(g_pack_mutex);
    return g_pack_data ? g_pack : std::string();  // pack_data=0: don't load the pack's AI databases
}

// Everything that looks at or changes the game image. Runs on the main thread before main().
static bool Setup(bool patch_it) {
    // Before anything else that could fail: the panel also shows when the rest is unsupported.
    if (!patch_it || ini::GetInt(IniPath(), "human_ai", "ingame_panel", 1))
        panel::Install(InDir("human_ai_panel"), patch_it);
    {
        std::string pack = PackToLoad();
        if (patch_it && !pack.empty() &&
            !aidata::InstallPackLoaders(InDir("human_ai_packs/") + pack, true, g_pack_data == 2))
            Log("aidata: pack '%s' strategies/templates can't be loaded on this game version", pack.c_str());
    }
    if (!Resolve() || !InstallHooks(patch_it)) {
        Log("human_ai disabled: the game build does not match what this library expects");
        return false;
    }
    FindGateFunction();
    // Optional: without it, air and navy simply run whenever the military minister does.
    bool theatre = g_theatre_ready = InstallTheatreHooks(patch_it);
    // Optional: without it, multiplayer gets no AI help (and human_ai stays off there).
    bool mp = InstallMultiplayerHooks(patch_it);
    // Optional: without it, AI packs can't be applied.
    g_defines_ready = defines::BuildRegistry();
    return patch_it || (theatre && mp && g_defines_ready);
}

static bool IsGameProcess() {
    char exe[MAX_PATH];
    uint32_t n = sizeof(exe);
    if (_NSGetExecutablePath(exe, &n) != 0) return false;
    const char* name = strrchr(exe, '/');
    return strcmp(name ? name + 1 : exe, "hoi4") == 0;
}

// Called from the library initializer (entry.cpp): dyld runs that once the game image is mapped,
// before the game's own initializers and main(). Anything else that loads this stand-in gets a
// plain pass-through.
void Startup() {
    if (!IsGameProcess()) return;
    Dl_info info;
    if (!dladdr((void*)&Startup, &info) || !info.dli_fname) return;
    snprintf(g_dir, sizeof(g_dir), "%s", info.dli_fname);
    if (char* slash = strrchr(g_dir, '/')) *slash = 0;

    struct stat st;
    if (stat(IniPath().c_str(), &st) != 0) {
        if (FILE* f = fopen(IniPath().c_str(), "w")) {
            fputs(kDefaultIni, f);
            fclose(f);
        }
    }

    // Keep the log from growing forever: past 1 MB, the old one is kept once as human_ai.log.old.
    if (stat(InDir("human_ai.log").c_str(), &st) == 0 && st.st_size > (1 << 20))
        rename(InDir("human_ai.log").c_str(), InDir("human_ai.log.old").c_str());

    Log("human_ai " HAI_VERSION " (macOS) loading");
    LoadConfig();
    if (scan::img.init()) {
        clock_t t0 = clock();
        g_resolved = Setup(true);
        patch::Seal();
        Log("startup: %s in %.2f s, %d code pages edited", g_resolved ? "hooked" : "left vanilla",
            (double)(clock() - t0) / CLOCKS_PER_SEC, patch::Pages());
    } else {
        Log("human_ai disabled: could not read the game image");
    }
    pthread_t th;
    if (pthread_create(&th, nullptr, Worker, nullptr) == 0) pthread_detach(th);
}

}  // namespace hai

// Offline check, no game needed: map the game binary at the addresses it is linked for (nothing
// runs) and do every lookup the real startup does, without patching. Logs to log_dir/human_ai.log.
// Returns 1 if everything resolved. The caller must leave those addresses free: see selftest.cpp.
extern "C" __attribute__((visibility("default")))
int HaiSelfTest(const char* exe_path, const char* log_dir, uint64_t hole_begin, uint64_t hole_end) {
    snprintf(g_dir, sizeof(g_dir), "%s", log_dir);
    Log("self-test on %s", exe_path);
    FILE* f = fopen(exe_path, "rb");
    if (!f) {
        Log("self-test: could not open the game binary");
        return 0;
    }
    mach_header_64 mh;
    std::string cmds;
    bool ok = fread(&mh, sizeof(mh), 1, f) == 1 && mh.magic == MH_MAGIC_64 && mh.cputype == CPU_TYPE_X86_64;
    if (ok) {
        cmds.resize(mh.sizeofcmds);
        ok = fread(&cmds[0], 1, cmds.size(), f) == cmds.size();
    }
    uint8_t* header = nullptr;
    const load_command* lc = ok ? reinterpret_cast<const load_command*>(cmds.data()) : nullptr;
    for (uint32_t i = 0; ok && i < mh.ncmds; ++i, lc = reinterpret_cast<const load_command*>((const char*)lc + lc->cmdsize)) {
        if (lc->cmd != LC_SEGMENT_64) continue;
        auto* seg = reinterpret_cast<const segment_command_64*>(lc);
        if (!seg->vmsize || !strcmp(seg->segname, SEG_PAGEZERO)) continue;
        void* want = reinterpret_cast<void*>(seg->vmaddr);
        // hole_begin..hole_end is reserved by the test tool for exactly this (selftest_hole.S).
        const bool reserved = seg->vmaddr >= hole_begin && seg->vmaddr + seg->vmsize <= hole_end;
        void* m = mmap(want, seg->vmsize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | (reserved ? MAP_FIXED : 0), -1, 0);
        if (m != want) {
            Log("self-test: address %p is in use in this process (got %p)", want, m);
            ok = false;
            break;
        }
        if (seg->filesize && (fseeko(f, (off_t)seg->fileoff, SEEK_SET) != 0 || fread(m, 1, seg->filesize, f) != seg->filesize)) {
            Log("self-test: short read of segment %.16s", seg->segname);
            ok = false;
            break;
        }
        if (!strcmp(seg->segname, SEG_TEXT)) header = static_cast<uint8_t*>(m);
    }
    fclose(f);
    if (!ok || !header) {
        Log("self-test: not an x86-64 Mach-O, or it could not be mapped");
        return 0;
    }
    ok = scan::img.init(header, 0) && Setup(false);
    // Optional: HAI_TEST_PACK=<folder> also parses a pack against the mapped image.
    if (const char* pack = getenv("HAI_TEST_PACK")) {
        if (ok && *pack) {
            aidata::InstallPackLoaders(pack, false, getenv("HAI_TEST_SCOPED") != nullptr);
            defines::ApplyResult r = defines::ApplyPack(pack, true);
            Log("self-test pack: %d applied, %d not found, %d gameplay ignored, %d arrays", r.applied, r.skipped, r.ignored,
                r.tables);
            defines::Restore();
        }
    }
    Log("self-test: %s", ok ? "PASS" : "FAIL");
    return ok ? 1 : 0;
}
