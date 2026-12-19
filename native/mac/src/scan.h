// Runtime lookups inside the loaded hoi4 Mach-O image: byte signatures and Itanium C++ RTTI.
// macOS counterpart of native/src/scan.h.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace scan {

struct Range {
    uint8_t* begin = nullptr;
    uint8_t* end = nullptr;
    bool contains(const void* p) const { return p >= begin && p < end; }
};

struct Image {
    uint8_t* base = nullptr;  // Mach-O header of the game
    Range text;     // __TEXT,__text     code
    Range cstring;  // __TEXT,__cstring  string literals
    Range tconst;   // __TEXT,__const    constants and RTTI names
    Range dconst;   // __DATA,__const    vtables and typeinfo
    Range data;     // whole __DATA segment (globals)
    Range all;      // first to last mapped byte
    // header = nullptr: the main executable of this process.
    bool init(const void* header = nullptr, intptr_t slide = 0);
    // Is p the address of a NUL-terminated literal in the image?
    bool is_string(const void* p) const { return cstring.contains(p) || tconst.contains(p); }
};

extern Image img;

// Pattern like "48 8B 0D ?? ?? ?? ?? E8". Returns every match in r.
std::vector<uint8_t*> find(const Range& r, const char* pattern);

// Target of a rip-relative disp32 that sits at p and ends an instruction at p + 4 + trail.
inline uint8_t* rel32(uint8_t* p, int trail = 0) {
    return p + 4 + trail + *reinterpret_cast<int32_t*>(p);
}

// Every position in r holding a rip-relative disp32 that resolves to target (the instruction
// ends `trail` bytes after the displacement). Returns the address of the displacement.
std::vector<uint8_t*> xrefs(const Range& r, const void* target, int trail = 0);

// Address of the string literal s in the image, or nullptr if missing or ambiguous.
const char* literal(const char* s);

// vtable (array of function pointers) of the complete object of class `name`,
// e.g. "CAIPoliticalMinister". nullptr if not found or ambiguous.
void** vtable(const char* name);

// RTTI class name ("CCountryAI") of a polymorphic object, or nullptr.
const char* class_name(const void* obj);

// Does code in [fn, fn + len) take the address of the C string s (lea reg, [rip+x])?
bool references_string(const uint8_t* fn, size_t len, const char* s);

// Can [p, p + n) be read without faulting? (the Windows build uses __try for this)
bool readable(const void* p, size_t n);

// Start of the function containing p: clang aligns functions to 16 bytes and opens them with
// `push rbp ; mov rbp, rsp`. nullptr if none is found within `max` bytes.
uint8_t* func_start(uint8_t* p, size_t max = 0x4000);

}  // namespace scan
