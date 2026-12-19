#include "ini.h"

#include <strings.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace ini {

static bool ReadLines(const std::string& path, std::vector<std::string>& lines) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    std::string cur;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        for (size_t i = 0; i < n; ++i) {
            if (buf[i] == '\n') {
                if (!cur.empty() && cur.back() == '\r') cur.pop_back();
                lines.push_back(cur);
                cur.clear();
            } else {
                cur += buf[i];
            }
        }
    }
    if (!cur.empty()) lines.push_back(cur);
    fclose(f);
    return true;
}

static std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// "[name]" -> name; empty if the line isn't a section header.
static bool SectionName(const std::string& line, std::string& name) {
    std::string t = Trim(line);
    if (t.size() < 2 || t[0] != '[') return false;
    size_t close = t.find(']');
    if (close == std::string::npos) return false;
    name = Trim(t.substr(1, close - 1));
    return true;
}

// "key = value" -> key, value; false for comments and anything else.
static bool KeyValue(const std::string& line, std::string& key, std::string& value) {
    std::string t = Trim(line);
    if (t.empty() || t[0] == ';' || t[0] == '#' || t[0] == '[') return false;
    size_t eq = t.find('=');
    if (eq == std::string::npos) return false;
    key = Trim(t.substr(0, eq));
    value = Trim(t.substr(eq + 1));
    return true;
}

std::string GetString(const std::string& path, const char* section, const char* key, const char* def) {
    std::vector<std::string> lines;
    if (!ReadLines(path, lines)) return def;
    bool in = false;
    std::string name, k, v;
    for (auto& line : lines) {
        if (SectionName(line, name)) in = strcasecmp(name.c_str(), section) == 0;
        else if (in && KeyValue(line, k, v) && strcasecmp(k.c_str(), key) == 0) return v;
    }
    return def;
}

int GetInt(const std::string& path, const char* section, const char* key, int def) {
    std::string v = GetString(path, section, key, "");
    char* end = nullptr;
    long n = strtol(v.c_str(), &end, 10);
    return end == v.c_str() ? def : (int)n;
}

bool Set(const std::string& path, const char* section, const char* key, const std::string& value) {
    std::vector<std::string> lines;
    ReadLines(path, lines);
    const std::string entry = std::string(key) + "=" + value;
    bool in = false, done = false;
    size_t section_end = std::string::npos;  // line after the last entry of the section
    std::string name, k, v;
    for (size_t i = 0; i < lines.size() && !done; ++i) {
        if (SectionName(lines[i], name)) {
            in = strcasecmp(name.c_str(), section) == 0;
            if (in) section_end = i + 1;
        } else if (in) {
            if (KeyValue(lines[i], k, v)) {
                if (strcasecmp(k.c_str(), key) == 0) {
                    lines[i] = entry;
                    done = true;
                }
                section_end = i + 1;
            }
        }
    }
    if (!done) {
        if (section_end == std::string::npos) {
            if (!lines.empty() && !Trim(lines.back()).empty()) lines.push_back("");
            lines.push_back(std::string("[") + section + "]");
            lines.push_back(entry);
        } else {
            lines.insert(lines.begin() + (long)section_end, entry);
        }
    }
    const std::string tmp = path + ".tmp" + std::to_string((long)getpid());
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    for (auto& line : lines) fprintf(f, "%s\n", line.c_str());
    bool ok = fclose(f) == 0;
    if (ok) ok = rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) unlink(tmp.c_str());
    return ok;
}

}  // namespace ini
