#include "patch.h"

#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <sys/mman.h>

#include <cstdlib>
#include <cstring>
#include <vector>

#include "scan.h"

namespace patch {

// Apple Silicon pages are 16 KiB even for translated processes, which see 4 KiB; 16 KiB is a
// multiple of both, so it's right on Intel Macs too.
constexpr uintptr_t kPage = 16384;

static std::vector<uintptr_t> g_pages;  // code pages replaced by anonymous copies, writable until Seal()
static uint8_t* g_stubs = nullptr;
static size_t g_stubs_used = 0;
constexpr size_t kStubsSize = 4 * kPage, kStub = 32;
static bool g_sealed = false;

static bool MakeWritable(uintptr_t page) {
    for (uintptr_t p : g_pages)
        if (p == page) return true;
    if (!scan::img.all.contains((void*)page) || !scan::img.all.contains((void*)(page + kPage - 1))) return false;
    void* copy = malloc(kPage);
    if (!copy) return false;
    memcpy(copy, (void*)page, kPage);
    void* m = mmap((void*)page, kPage, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    if (m != (void*)page) {
        free(copy);
        return false;
    }
    memcpy((void*)page, copy, kPage);
    free(copy);
    g_pages.push_back(page);
    return true;
}

bool Code(void* addr, const void* bytes, size_t n) {
    if (g_sealed || !n) return false;
    const uintptr_t first = (uintptr_t)addr & ~(kPage - 1), last = ((uintptr_t)addr + n - 1) & ~(kPage - 1);
    for (uintptr_t p = first; p <= last; p += kPage)
        if (!MakeWritable(p)) return false;
    memcpy(addr, bytes, n);
    return true;
}

bool Call(uint8_t* call, void* stub) {
    const long long rel = (uint8_t*)stub - (call + 5);
    if (!stub || call[0] != 0xE8 || rel != (int32_t)rel) return false;
    const int32_t r = (int32_t)rel;
    return Code(call + 1, &r, 4);
}

bool Slot(void** slot, void* value) {
    // __DATA is writable; ask anyway in case a later build moves vtables to a read-only segment.
    const uintptr_t page = (uintptr_t)slot & ~(kPage - 1);
    vm_protect(mach_task_self(), page, kPage, false, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    if (!scan::readable(slot, sizeof(void*))) return false;
    *slot = value;
    return *slot == value;
}

void* Stub(void* ctx, void* target) {
    if (g_sealed) return nullptr;
    if (!g_stubs) {
        // Within rel32 reach of every call site: just past the image, stepping up until free.
        const uintptr_t end = ((uintptr_t)scan::img.all.end + kPage - 1) & ~(kPage - 1);
        for (uintptr_t d = 0; d < 0x60000000 && !g_stubs; d += 0x100000) {
            void* m = mmap((void*)(end + d), kStubsSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (m == MAP_FAILED) continue;
            const long long far = (uint8_t*)m - scan::img.text.begin;
            if (far > 0 && far < 0x7F000000) g_stubs = (uint8_t*)m;
            else munmap(m, kStubsSize);
        }
    }
    if (!g_stubs || g_stubs_used + kStub > kStubsSize) return nullptr;
    uint8_t* s = g_stubs + g_stubs_used;
    g_stubs_used += kStub;
    s[0] = 0x49; s[1] = 0xBA; memcpy(s + 2, &ctx, 8);      // mov r10, ctx
    s[10] = 0x48; s[11] = 0xB8; memcpy(s + 12, &target, 8); // mov rax, target
    s[20] = 0xFF; s[21] = 0xE0;                             // jmp rax
    return s;
}

void Seal() {
    if (g_sealed) return;
    g_sealed = true;
    for (uintptr_t p : g_pages) {
        mprotect((void*)p, kPage, PROT_READ | PROT_EXEC);
        sys_icache_invalidate((void*)p, kPage);
    }
    if (g_stubs) {
        mprotect(g_stubs, kStubsSize, PROT_READ | PROT_EXEC);
        sys_icache_invalidate(g_stubs, kStubsSize);
    }
}

int Pages() { return (int)g_pages.size(); }

}  // namespace patch
