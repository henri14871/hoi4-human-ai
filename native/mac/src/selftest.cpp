// Offline check of the macOS library against a game binary, without running the game:
//   hai_selftest <path to hoi4.app/Contents/MacOS/hoi4> [folder for human_ai.log]
// This tool contains the library's code and is linked high in the address space (see build.sh),
// leaving the game's own addresses free; the game is mapped there (nothing in it runs) and every
// lookup the real startup does is run against it, without patching.
#include <cstdio>

#include <cstdint>

extern "C" int HaiSelfTest(const char* exe_path, const char* log_dir, uint64_t hole_begin, uint64_t hole_end);
// selftest_hole.S and build.sh reserve this range (too far from our code to name by symbol).
constexpr uint64_t kHole = 0x100000000, kHoleSize = 0x10000000;

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <hoi4 binary> [log folder]\n", argv[0]);
        return 2;
    }
    const char* log_dir = argc > 2 ? argv[2] : ".";
    int ok = HaiSelfTest(argv[1], log_dir, kHole, kHole + kHoleSize);
    printf("%s (details: %s/human_ai.log)\n", ok ? "PASS" : "FAIL", log_dir);
    return ok ? 0 : 1;
}
