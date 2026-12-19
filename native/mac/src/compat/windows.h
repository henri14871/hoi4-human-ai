// Just enough of <windows.h> for the shared, platform-neutral sources in native/src
// (prepare.cpp, hai.h) to build on macOS unchanged. Paths are given with backslashes there;
// everything here turns them into forward slashes first.
#pragma once
#include <dirent.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <string>

typedef uint32_t DWORD;
typedef void* LPVOID;
typedef void* HANDLE;
#define WINAPI
#define MAX_PATH 1024
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define FILE_ATTRIBUTE_DIRECTORY 0x10

namespace hai_compat {
inline std::string Path(const char* p) {
    std::string s = p ? p : "";
    for (char& c : s)
        if (c == '\\') c = '/';
    return s;
}
struct Find {
    DIR* dir;
    std::string folder, pattern;
};
}  // namespace hai_compat

inline int fopen_s(FILE** f, const char* path, const char* mode) {
    *f = fopen(hai_compat::Path(path).c_str(), mode);
    return *f ? 0 : 1;
}

struct WIN32_FIND_DATAA {
    DWORD dwFileAttributes;
    char cFileName[MAX_PATH];
};

inline bool FindNextFileA(HANDLE h, WIN32_FIND_DATAA* fd) {
    auto* f = static_cast<hai_compat::Find*>(h);
    while (dirent* e = readdir(f->dir)) {
        if (fnmatch(f->pattern.c_str(), e->d_name, FNM_CASEFOLD) != 0) continue;
        struct stat st;
        bool is_dir = stat((f->folder + "/" + e->d_name).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
        fd->dwFileAttributes = is_dir ? FILE_ATTRIBUTE_DIRECTORY : 0;
        snprintf(fd->cFileName, sizeof(fd->cFileName), "%s", e->d_name);
        return true;
    }
    return false;
}

inline bool FindClose(HANDLE h) {
    auto* f = static_cast<hai_compat::Find*>(h);
    closedir(f->dir);
    delete f;
    return true;
}

// pattern: "<folder>\<wildcard>"
inline HANDLE FindFirstFileA(const char* pattern, WIN32_FIND_DATAA* fd) {
    std::string p = hai_compat::Path(pattern);
    size_t slash = p.rfind('/');
    std::string folder = slash == std::string::npos ? "." : p.substr(0, slash);
    DIR* d = opendir(folder.c_str());
    if (!d) return INVALID_HANDLE_VALUE;
    auto* f = new hai_compat::Find{d, folder, slash == std::string::npos ? p : p.substr(slash + 1)};
    if (FindNextFileA(f, fd)) return f;
    FindClose(f);
    return INVALID_HANDLE_VALUE;
}

inline bool CreateDirectoryA(const char* path, void*) { return mkdir(hai_compat::Path(path).c_str(), 0755) == 0; }
inline bool DeleteFileA(const char* path) { return unlink(hai_compat::Path(path).c_str()) == 0; }
