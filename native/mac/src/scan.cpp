#include "scan.h"

#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>

#include <cctype>
#include <cstdio>
#include <cstring>

namespace scan {

Image img;

bool Image::init(const void* header, intptr_t slide) {
    const mach_header_64* mh = static_cast<const mach_header_64*>(header);
    if (!mh) {
        mh = reinterpret_cast<const mach_header_64*>(_dyld_get_image_header(0));
        slide = _dyld_get_image_vmaddr_slide(0);
    }
    if (!mh || mh->magic != MH_MAGIC_64 || mh->cputype != CPU_TYPE_X86_64) return false;
    base = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(mh));
    all = Range{};
    auto* lc = reinterpret_cast<const load_command*>(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; ++i, lc = reinterpret_cast<const load_command*>((const uint8_t*)lc + lc->cmdsize)) {
        if (lc->cmd != LC_SEGMENT_64) continue;
        auto* seg = reinterpret_cast<const segment_command_64*>(lc);
        if (!strcmp(seg->segname, SEG_PAGEZERO)) continue;
        Range s{reinterpret_cast<uint8_t*>(seg->vmaddr + slide), reinterpret_cast<uint8_t*>(seg->vmaddr + slide + seg->vmsize)};
        if (!all.begin || s.begin < all.begin) all.begin = s.begin;
        if (s.end > all.end) all.end = s.end;
        if (!strcmp(seg->segname, SEG_DATA)) data = s;
        auto* sec = reinterpret_cast<const section_64*>(seg + 1);
        for (uint32_t k = 0; k < seg->nsects; ++k, ++sec) {
            Range r{reinterpret_cast<uint8_t*>(sec->addr + slide), reinterpret_cast<uint8_t*>(sec->addr + slide + sec->size)};
            bool in_text = !strncmp(sec->segname, SEG_TEXT, 16), in_data = !strncmp(sec->segname, SEG_DATA, 16);
            if (in_text && !strncmp(sec->sectname, "__text", 16)) text = r;
            else if (in_text && !strncmp(sec->sectname, "__cstring", 16)) cstring = r;
            else if (in_text && !strncmp(sec->sectname, "__const", 16)) tconst = r;
            else if (in_data && !strncmp(sec->sectname, "__const", 16)) dconst = r;
        }
    }
    return text.begin && cstring.begin && tconst.begin && dconst.begin && data.begin;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::vector<uint8_t*> find(const Range& r, const char* pattern) {
    std::vector<int> pat;  // -1 = wildcard
    for (const char* p = pattern; *p;) {
        if (*p == ' ') { ++p; continue; }
        if (*p == '?') { pat.push_back(-1); p += (p[1] == '?') ? 2 : 1; continue; }
        pat.push_back(hexval(p[0]) << 4 | hexval(p[1]));
        p += 2;
    }
    std::vector<uint8_t*> hits;
    if (pat.empty() || r.end - r.begin < (ptrdiff_t)pat.size()) return hits;
    const int first = pat[0];
    for (uint8_t* p = r.begin; p + pat.size() <= r.end; ++p) {
        if (first >= 0) {
            p = static_cast<uint8_t*>(memchr(p, first, (r.end - pat.size() + 1) - p));
            if (!p) break;
        }
        size_t i = 1;
        while (i < pat.size() && (pat[i] < 0 || p[i] == pat[i])) ++i;
        if (i == pat.size()) hits.push_back(p);
    }
    return hits;
}

std::vector<uint8_t*> xrefs(const Range& r, const void* target, int trail) {
    std::vector<uint8_t*> hits;
    const uint8_t* t = static_cast<const uint8_t*>(target) - trail;
    for (uint8_t* p = r.begin; p + 4 <= r.end; ++p) {
        int32_t d;
        memcpy(&d, p, 4);
        if (p + 4 + d == t) hits.push_back(p);
    }
    return hits;
}

static uint8_t* find_bytes(const Range& r, const void* needle, size_t n, size_t align = 1, uint8_t* from = nullptr) {
    const uint8_t first = *static_cast<const uint8_t*>(needle);
    for (uint8_t* p = from ? from : r.begin; p + n <= r.end; ++p) {
        p = static_cast<uint8_t*>(memchr(p, first, (r.end - n + 1) - p));
        if (!p) return nullptr;
        if (((uintptr_t)p % align) == 0 && !memcmp(p, needle, n)) return p;
    }
    return nullptr;
}

const char* literal(const char* s) {
    const size_t n = strlen(s) + 1;
    const char* found = nullptr;
    for (const Range* r : {&img.cstring, &img.tconst}) {
        for (uint8_t* p = find_bytes(*r, s, n); p; p = find_bytes(*r, s, n, 1, p + 1)) {
            if (p != r->begin && p[-1] != 0) continue;  // tail of a longer string
            if (found) return nullptr;
            found = reinterpret_cast<const char*>(p);
        }
    }
    return found;
}

// Itanium C++ ABI: a vtable is { offset_to_top, typeinfo*, slot0, slot1, ... } and a typeinfo is
// { vtable of its own type_info class, const char* name, ... } where name is "<length><name>".
void** vtable(const char* name) {
    char mangled[256];
    if (strlen(name) > 240) return nullptr;
    snprintf(mangled, sizeof(mangled), "%zu%s", strlen(name), name);
    const size_t n = strlen(mangled) + 1;
    void** result = nullptr;
    for (const Range* names : {&img.tconst, &img.cstring}) {
        for (uint8_t* nm = find_bytes(*names, mangled, n); nm; nm = find_bytes(*names, mangled, n, 1, nm + 1)) {
            // The name may follow other constants directly, so don't require a NUL before it;
            // a real one is pointed to by a typeinfo's second field.
            const uint64_t nm_va = (uint64_t)nm;
            for (uint8_t* ref = find_bytes(img.dconst, &nm_va, 8, 8); ref; ref = find_bytes(img.dconst, &nm_va, 8, 8, ref + 8)) {
                const uint64_t ti = (uint64_t)(ref - 8);
                for (uint8_t* p = find_bytes(img.dconst, &ti, 8, 8); p; p = find_bytes(img.dconst, &ti, 8, 8, p + 8)) {
                    if (p - 8 < img.dconst.begin || p + 16 > img.dconst.end) continue;
                    int64_t offset_to_top;
                    void* first;
                    memcpy(&offset_to_top, p - 8, 8);
                    memcpy(&first, p + 8, 8);
                    if (offset_to_top != 0 || !img.text.contains(first)) continue;  // secondary base, or not a vtable
                    if (result) return nullptr;  // ambiguous
                    result = reinterpret_cast<void**>(p + 8);
                }
            }
        }
    }
    return result;
}

bool readable(const void* p, size_t n) {
    if (!p) return false;
    uint8_t buf[64];
    while (n) {
        mach_vm_size_t chunk = n < sizeof(buf) ? n : sizeof(buf), got = 0;
        if (mach_vm_read_overwrite(mach_task_self(), (mach_vm_address_t)p, chunk, (mach_vm_address_t)buf, &got) != KERN_SUCCESS ||
            got != chunk)
            return false;
        p = static_cast<const uint8_t*>(p) + chunk;
        n -= chunk;
    }
    return true;
}

const char* class_name(const void* obj) {
    if (!readable(obj, 8)) return nullptr;
    void** vt = *reinterpret_cast<void** const*>(obj);
    if (!img.dconst.contains(vt) || !img.dconst.contains(vt - 1)) return nullptr;
    auto* ti = static_cast<uint8_t*>(vt[-1]);
    if (!img.data.contains(ti) || !img.data.contains(ti + 15)) return nullptr;
    const char* n = *reinterpret_cast<const char**>(ti + 8);
    if (!img.is_string(n) || !isdigit((unsigned char)n[0])) return nullptr;  // nested names start with 'N'
    while (isdigit((unsigned char)*n)) ++n;
    return n;
}

bool references_string(const uint8_t* fn, size_t len, const char* s) {
    for (size_t i = 0; i + 7 <= len; ++i) {
        // lea r64, [rip+disp32]: REX.W (48 or 4C), 8D, modrm with mod=00 rm=101
        if ((fn[i] == 0x48 || fn[i] == 0x4C) && fn[i + 1] == 0x8D && (fn[i + 2] & 0xC7) == 0x05) {
            int32_t d;
            memcpy(&d, fn + i + 3, 4);
            auto target = (const char*)(fn + i + 7 + d);
            if (img.is_string(target) && !strcmp(target, s)) return true;
        }
    }
    return false;
}

uint8_t* func_start(uint8_t* p, size_t max) {
    uint8_t* q = reinterpret_cast<uint8_t*>((uintptr_t)p & ~(uintptr_t)15);
    for (; q >= img.text.begin && (size_t)(p - q) <= max; q -= 16)
        if (q[0] == 0x55 && q[1] == 0x48 && q[2] == 0x89 && q[3] == 0xE5) return q;
    return nullptr;
}

}  // namespace scan
