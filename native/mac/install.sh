#!/bin/bash
# Install or remove Human AI in the macOS (Steam) copy of Hearts of Iron IV.
#
#   ./install.sh              install (or update)
#   ./install.sh uninstall    put the game back as it was
#   HOI4_DIR=/path/to/game ./install.sh    if the game isn't in Steam's default library
#
# What install does, all inside the game folder:
#   libsteam_api.dylib       Steam's own library is renamed to libsteam_api_real.dylib, and Human
#                            AI's library takes its name. It loads with the game and passes every
#                            Steam call straight through to the real one.
#   human_ai_panel           the Human AI panel inside the game. The library loads it into the
#                            game itself, so no mod or playset is needed.
#   HumanAI.app              the optional separate settings window
#   human_ai.ini             your choices (created on first run; kept on uninstall)
#
# A Steam update or "Verify integrity of game files" puts Steam's library back, which switches
# Human AI off (the game is then plain vanilla). Run this again to switch it back on.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
GAME="${HOI4_DIR:-$HOME/Library/Application Support/Steam/steamapps/common/Hearts of Iron IV}"
DOCS_MOD="${HOI4_DOCS_MOD:-$HOME/Documents/Paradox Interactive/Hearts of Iron IV/mod}"

# Built files: next to this script in a release zip, in out/ and workshop/ in the source tree.
SRC="$HERE"
[ -f "$SRC/libsteam_api.dylib" ] || SRC="$HERE/out"
PANEL="$HERE/panel"
[ -d "$PANEL" ] || PANEL="$HERE/../../workshop"

die() { echo "error: $*" >&2; exit 1; }
ours() { grep -q "human_ai.ini" "$1" 2>/dev/null; }  # is this file Human AI's library?

# Earlier versions put the panel in the Documents mod folder for the launcher. The library now
# loads it itself, and both together would define the panel twice, so remove that copy (only ours).
remove_old_mod() {
    local desc="$DOCS_MOD/human_ai.mod"
    if grep -q 'name="Human AI"' "$desc" 2>/dev/null && grep -q 'path="mod/human_ai"' "$desc"; then
        rm -rf "$DOCS_MOD/human_ai" "$desc"
        echo "Removed the old Human AI launcher mod: the panel is now built in."
        echo "If Human AI is in a playset, take it out there."
    fi
}

[ -d "$GAME/hoi4.app" ] || die "Hearts of Iron IV not found in: $GAME
Set HOI4_DIR to the game folder (Steam: right-click the game > Manage > Browse local files)."
if pgrep -x hoi4 >/dev/null; then die "Hearts of Iron IV is running. Quit the game first."; fi

LIB="$GAME/libsteam_api.dylib"
REAL="$GAME/libsteam_api_real.dylib"

if [ "${1:-install}" = "uninstall" ]; then
    if [ -f "$REAL" ]; then
        if ours "$LIB" || [ ! -f "$LIB" ]; then mv -f "$REAL" "$LIB"; else rm -f "$REAL"; fi
    elif ours "$LIB"; then
        die "Steam's library is missing. In Steam: right-click the game > Properties > Installed Files > Verify integrity."
    fi
    rm -rf "$GAME/HumanAI.app" "$GAME/human_ai_panel"
    remove_old_mod
    echo "Human AI removed. (human_ai.ini, human_ai.log and human_ai_packs in the game folder were left alone.)"
    exit 0
fi

[ -f "$SRC/libsteam_api.dylib" ] && [ -d "$SRC/HumanAI.app" ] || die "nothing to install in $SRC (run build.sh first)"
ours "$SRC/libsteam_api.dylib" || die "$SRC/libsteam_api.dylib is not Human AI's library"
[ -d "$PANEL/interface" ] || die "the in-game panel's files are missing from $PANEL"

if [ -f "$LIB" ] && ! ours "$LIB"; then
    mv -f "$LIB" "$REAL"  # first install, or Steam restored its own library since
elif [ ! -f "$REAL" ]; then
    die "Steam's libsteam_api.dylib is missing from the game folder. Verify the game files in Steam, then run this again."
fi
cp -f "$SRC/libsteam_api.dylib" "$LIB"
rm -rf "$GAME/HumanAI.app" "$GAME/human_ai_panel"
cp -R "$SRC/HumanAI.app" "$GAME/HumanAI.app"
mkdir -p "$GAME/human_ai_panel"
for part in common interface localisation; do
    [ -d "$PANEL/$part" ] && cp -R "$PANEL/$part" "$GAME/human_ai_panel/"
done
# Downloaded files are quarantined by macOS, which would stop the game from loading them.
xattr -dr com.apple.quarantine "$LIB" "$GAME/HumanAI.app" "$GAME/human_ai_panel" 2>/dev/null || true
remove_old_mod

echo "Human AI installed in: $GAME"
echo "Start the game from Steam as usual. In a game, the Human AI button is at the bottom left of the map."
