// The in-game panel, built in: the game loads the panel's files (workshop/, installed next to this
// library as human_ai_panel/) as if they were part of the game, so it needs no launcher playset.
#pragma once
#include <string>

namespace panel {

// Hook the game's file-system mounts so that panel_dir is added right after the game mounts its
// own folders, before it loads anything. With patch=false only the lookups run (self-test).
bool Install(const std::string& panel_dir, bool patch = true);
// Was the panel folder added this session?
bool Mounted();

}  // namespace panel
