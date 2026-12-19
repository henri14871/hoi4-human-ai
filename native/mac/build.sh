#!/bin/bash
# Build the macOS version of Human AI. Needs only Apple's Command Line Tools
# (xcode-select --install). Output goes to native/mac/out:
#   libsteam_api.dylib  the mod: stands in for Steam's library of that name in the game folder
#                       and passes everything through to the real one (libsteam_api_real.dylib)
#   HumanAI.app         the settings window
#   hai_selftest        offline check against a game binary (no game launch)
set -euo pipefail
cd "$(dirname "$0")"
OUT=out
OBJ=out/obj
mkdir -p "$OBJ"

# The game is an Intel binary (it runs under Rosetta 2 on Apple Silicon), so the library is too.
CXX="clang++ -arch x86_64 -mmacosx-version-min=10.13 -std=c++17 -O2 -Wall -Wno-unused-function -fvisibility=hidden -Isrc -Isrc/compat -I../src"

# What the game folder will hold after install: the real Steam library under a new name.
# Linking against this stub makes our library re-export it without needing Steam's file here.
cat > "$OBJ/libsteam_api_real.tbd" <<'TBD'
--- !tapi-tbd
tbd-version:     4
targets:         [ x86_64-macos ]
install-name:    '@loader_path/libsteam_api_real.dylib'
...
TBD

# entry.cpp must stay last: see the comment in it.
SRCS="src/hai_mac.cpp src/scan.cpp src/patch.cpp src/ini.cpp src/defines_mac.cpp src/aidata_mac.cpp src/panel.cpp ../src/prepare.cpp src/thunk.S src/entry.cpp"
$CXX -dynamiclib $SRCS -o "$OUT/libsteam_api.dylib" \
    -install_name @loader_path/libsteam_api.dylib \
    -Wl,-reexport_library,"$OBJ/libsteam_api_real.tbd"

# Linked far above the game's own addresses so the self-test can map the game where it expects to be.
$CXX src/selftest.cpp src/selftest_hole.S $SRCS -o "$OUT/hai_selftest" \
    -Wl,-no_pie -Wl,-image_base,0x400000000 -Wl,-segaddr,__HOLE,0x100000000

if [ -f app/HumanAI.mm ]; then
    APP="$OUT/HumanAI.app"
    rm -rf "$APP"
    mkdir -p "$APP/Contents/MacOS"
    cp app/Info.plist "$APP/Contents/Info.plist"
    clang++ -arch x86_64 -arch arm64 -mmacosx-version-min=10.13 -std=c++17 -O2 -Wall -fobjc-arc -Isrc \
        app/HumanAI.mm src/ini.cpp -framework Cocoa -o "$APP/Contents/MacOS/HumanAI"
    codesign --force --sign - "$APP" 2>/dev/null || true
fi
codesign --force --sign - "$OUT/libsteam_api.dylib" 2>/dev/null || true

echo "built: $OUT/libsteam_api.dylib $( [ -d "$OUT/HumanAI.app" ] && echo "$OUT/HumanAI.app" ) $OUT/hai_selftest"
