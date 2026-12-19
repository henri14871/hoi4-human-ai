// Small .ini reader/writer: the macOS stand-in for GetPrivateProfile*/WritePrivateProfileString.
// Shared by the game library and the settings window.
#pragma once
#include <string>

namespace ini {

// Value of [section] key, or def. Section and key names are case-insensitive.
std::string GetString(const std::string& path, const char* section, const char* key, const char* def = "");
// Leading integer of the value ("1 ; note" is 1), or def if missing or not a number.
int GetInt(const std::string& path, const char* section, const char* key, int def);
// Set [section] key=value, keeping every other line. The file is replaced in one step, so a
// reader never sees it half written.
bool Set(const std::string& path, const char* section, const char* key, const std::string& value);

}  // namespace ini
