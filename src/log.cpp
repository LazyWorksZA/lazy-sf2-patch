#include "log.h"

#include "log_history_logic.h"

#include <windows.h>

#include <share.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace LazyWorks::SF2Patch::log {
namespace {

CRITICAL_SECTION g_lock;
FILE* g_file = nullptr;
char g_history_note[512] = {};  // what the history step did, written as the first line(s) of the new log

void note(const char* fmt, ...) {
    const size_t used = std::strlen(g_history_note);
    if (used + 1 >= sizeof(g_history_note)) return;
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(g_history_note + used, sizeof(g_history_note) - used, fmt, args);
    va_end(args);
}

/// <summary>
/// Copies the log about to be truncated to %LOCALAPPDATA%\LazySF2Patch\logs and prunes that folder. Plain kernel32
/// only (loader lock); never throws and never stops the logger: the outcome goes to g_history_note.
/// </summary>
void keep_history_impl(const wchar_t* current) {
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(current, GetFileExInfoStandard, &info)) return;  // no previous log
    if (info.nFileSizeHigh == 0 && info.nFileSizeLow == 0) return;
    wchar_t local[MAX_PATH] = {};
    const DWORD ln = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (ln == 0 || ln >= MAX_PATH - 80) return;
    const std::wstring base = std::wstring(local) + L"\\LazySF2Patch";
    const std::wstring dir = base + L"\\logs";
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    const DWORD a = GetFileAttributesW(dir.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT)) {
        note("log: history folder is not usable (attributes 0x%lx)\n", static_cast<unsigned long>(a));
        return;
    }

    FILETIME lt{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&info.ftLastWriteTime, &lt) || !FileTimeToSystemTime(&lt, &st)) {
        note("log: history: bad last write time (error %lu)\n", static_cast<unsigned long>(GetLastError()));
        return;
    }
    const std::wstring stem = history_name(st);  // lazysf2-YYYYMMDD-HHMMSS.log
    std::wstring target;
    for (int i = 1; i < 100; ++i) {
        target = i == 1 ? stem : stem.substr(0, stem.size() - 4) + L"-" + std::to_wstring(i) + L".log";
        if (GetFileAttributesW((dir + L"\\" + target).c_str()) == INVALID_FILE_ATTRIBUTES) break;
        target.clear();
    }
    if (target.empty()) {
        note("log: history: no free name for %ls\n", stem.c_str());
    } else if (!CopyFileW(current, (dir + L"\\" + target).c_str(), TRUE)) {
        note("log: history: could not keep the previous log (error %lu)\n", static_cast<unsigned long>(GetLastError()));
    } else {
        note("log: kept the previous log as %ls\n", target.c_str());
    }

    std::vector<HistFile> files;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\lazysf2-*.log").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            if (!parse_history_name(fd.cFileName)) continue;  // only our own names are counted and pruned
            HistFile f;
            f.name = fd.cFileName;
            f.bytes = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            f.write_time = (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
            files.push_back(std::move(f));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    unsigned pruned = 0;
    DWORD fail = 0;
    for (size_t i : to_prune(files)) {
        if (DeleteFileW((dir + L"\\" + files[i].name).c_str())) {
            ++pruned;
        } else {
            fail = GetLastError();
        }
    }
    if (pruned) note("log: pruned %u old logs\n", pruned);
    if (fail) note("log: history: could not delete an old log (error %lu)\n", static_cast<unsigned long>(fail));
}

void keep_history(const wchar_t* current) {
    try {
        keep_history_impl(current);
    } catch (...) {
        note("log: history: skipped after an exception\n");
    }
}

bool can_write_existing(const wchar_t* path) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

void flush_history_note() {
    if (!g_file || !g_history_note[0]) return;
    std::fputs(g_history_note, g_file);
    std::fflush(g_file);
}

}  // namespace

std::wstring log_path(const std::wstring& path) {
    wchar_t profile[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return path;
    while (n > 0 && profile[n - 1] == L'\\') profile[--n] = 0;
    if (n == 0 || path.size() < n) return path;
    if (CompareStringOrdinal(path.c_str(), static_cast<int>(n), profile, static_cast<int>(n), TRUE) != CSTR_EQUAL) {
        return path;
    }
    if (path.size() > n && path[n] != L'\\') return path;  // a sibling like <profile>2 is not under the profile
    return L"%USERPROFILE%" + path.substr(n);
}

std::wstring log_file_path(const std::wstring& module_path, const wchar_t* name) {
    const size_t slash = module_path.find_last_of(L'\\');
    return slash == std::wstring::npos ? std::wstring(name) : module_path.substr(0, slash + 1) + name;
}

void open(const wchar_t* name) {
    InitializeCriticalSection(&g_lock);

    wchar_t path[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(name ? nullptr : reinterpret_cast<HMODULE>(&__ImageBase), path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    const std::wstring file = log_file_path(path, name ? name : L"lazysf2.log");

    if (name) {  // the exporter DLL: its own log in the exe folder, no history, no fallback
        g_file = _wfsopen(file.c_str(), L"w", _SH_DENYNO);
        return;
    }

    // Keep history only for the log this run will truncate: the game-folder one when it can be written.
    const DWORD pa = GetFileAttributesW(file.c_str());
    const bool game_log_kept = pa != INVALID_FILE_ATTRIBUTES && !(pa & FILE_ATTRIBUTE_READONLY) && can_write_existing(file.c_str());
    if (game_log_kept) keep_history(file.c_str());

    g_file = _wfsopen(file.c_str(), L"w", _SH_DENYNO);  // truncate on every start; readable while running
    if (g_file) {
        flush_history_note();
        return;
    }
    // The game folder is not writable (an install under Program Files run without elevation, and no VirtualStore
    // copy): %LOCALAPPDATA%\LazySF2Patch\lazysf2.log instead. Plain kernel32 calls only: this runs under the loader lock.
    const DWORD err = GetLastError();
    wchar_t local[MAX_PATH] = {};
    const DWORD ln = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (ln == 0 || ln >= MAX_PATH - 40) return;
    std::wstring dir = std::wstring(local) + L"\\LazySF2Patch";
    CreateDirectoryW(dir.c_str(), nullptr);
    const DWORD a = GetFileAttributesW(dir.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY) || (a & FILE_ATTRIBUTE_REPARSE_POINT)) return;
    const std::wstring fallback = dir + L"\\lazysf2.log";
    keep_history(fallback.c_str());
    g_file = _wfsopen(fallback.c_str(), L"w", _SH_DENYNO);
    if (!g_file) return;
    char why[512];
    std::snprintf(why, sizeof(why), "log: %ls is not writable (error %lu); logging to %ls instead", log_path(file).c_str(),
                  static_cast<unsigned long>(err), log_path(fallback).c_str());
    std::fprintf(g_file, "%s\n", why);
    std::fflush(g_file);
    flush_history_note();

}

void close() {
    if (g_file) {
        fclose(g_file);
        g_file = nullptr;
    }
    DeleteCriticalSection(&g_lock);
}

void write(const char* fmt, ...) {
    if (!g_file) return;
    SYSTEMTIME t;
    GetLocalTime(&t);

    EnterCriticalSection(&g_lock);
    fprintf(g_file, "%02u:%02u:%02u.%03u [%5lu] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
            GetCurrentThreadId());
    va_list args;
    va_start(args, fmt);
    vfprintf(g_file, fmt, args);
    va_end(args);
    fputc('\n', g_file);
    fflush(g_file);
    LeaveCriticalSection(&g_lock);
}

}  // namespace LazyWorks::SF2Patch::log
