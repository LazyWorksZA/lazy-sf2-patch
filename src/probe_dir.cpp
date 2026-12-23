#include "probe_dir.h"

#include <windows.h>

#include <mutex>

#include "log.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

std::once_flag g_once;
std::wstring g_dir;  // empty = probe off; written once under g_once, read-only afterwards

// True if path is dir itself or inside it (case-insensitive, separator boundary).
bool inside_folder(const std::wstring& path, std::wstring dir) {
    while (dir.size() > 1 && dir.back() == L'\\') dir.pop_back();
    if (path.size() < dir.size()) return false;
    if (CompareStringOrdinal(path.c_str(), static_cast<int>(dir.size()), dir.c_str(), static_cast<int>(dir.size()),
                             TRUE) != CSTR_EQUAL) {
        return false;
    }
    return path.size() == dir.size() || path[dir.size()] == L'\\' || dir.back() == L'\\';
}

bool is_absolute(const wchar_t* p) {
    if (!p[0] || !p[1]) return false;
    const bool drive = ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) && p[1] == L':' &&
                       (p[2] == L'\\' || p[2] == L'/');
    const bool unc = (p[0] == L'\\' && p[1] == L'\\') || (p[0] == L'/' && p[1] == L'/');
    return drive || unc;
}

void init() {
    wchar_t dir[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"LAZYSF2_PROBE_DIR", dir, MAX_PATH);
    if (n == 0) {
        LOG("probe: off (LAZYSF2_PROBE_DIR not set)");
        return;
    }
    wchar_t exe[MAX_PATH];
    const DWORD en = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wchar_t* slash = en != 0 && en < MAX_PATH ? wcsrchr(exe, L'\\') : nullptr;
    if (slash) *slash = L'\0';
    if (n >= MAX_PATH || !slash || !probe_dir_valid(dir, exe, g_dir)) {
        g_dir.clear();
        LOG("probe: off (LAZYSF2_PROBE_DIR is not an existing directory outside the game folder)");
        return;
    }
    LOG("probe: on, dumping to %ls (Ctrl+Shift+D takes a snapshot)", g_dir.c_str());
}

}  // namespace

bool probe_dir_valid(const wchar_t* value, const std::wstring& game_dir, std::wstring& out) {
    if (!is_absolute(value)) return false;
    wchar_t full[MAX_PATH];
    const DWORD n = GetFullPathNameW(value, MAX_PATH, full, nullptr);
    if (n == 0 || n >= MAX_PATH) return false;
    const DWORD attrs = GetFileAttributesW(full);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return false;
    if (inside_folder(full, game_dir)) return false;
    out = full;
    while (out.size() > 3 && out.back() == L'\\') out.pop_back();
    return true;
}

const wchar_t* probe_output_dir() {
    std::call_once(g_once, init);
    return g_dir.empty() ? nullptr : g_dir.c_str();
}

}  // namespace LazyWorks::SF2Patch::hooks
