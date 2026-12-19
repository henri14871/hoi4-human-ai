// In-memory patching of the running game on macOS.
//
// Apple Silicon (where the Intel-only game runs under Rosetta 2) refuses to make a file-backed
// code page writable and then executable again, and Rosetta ignores pages swapped in behind its
// back. What does work is replacing the page with an anonymous copy (mmap MAP_FIXED), editing
// that, and making it executable again. A page is not executable while it is being edited, so
// all code patches are made from the library's initializer, before the game's main() and before
// any game thread exists; Seal() then closes patching for good.
#pragma once
#include <cstddef>
#include <cstdint>

namespace patch {

// Overwrite n bytes of game code. Only before Seal().
bool Code(void* addr, const void* bytes, size_t n);
// Point the `call rel32` at `call` to `stub` (which must be within +-2 GB: see Stub).
bool Call(uint8_t* call, void* stub);
// Overwrite a pointer in the game's data (a vtable slot). Allowed at any time.
bool Slot(void** slot, void* value);
// Small trampoline near the game image: mov r10, ctx ; mov rax, target ; jmp rax.
// nullptr if no memory near the image is available. Only before Seal().
void* Stub(void* ctx, void* target);
// Make every edited page and the trampolines executable. No code patches after this.
void Seal();
// Number of code pages replaced so far (for the log).
int Pages();

}  // namespace patch
