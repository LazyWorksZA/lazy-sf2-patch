// The stand-ins for the functions that Windows 7 does not have.
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>

#include "test_checks.h"
#include "win7_imports.h"

namespace {

// Stands in for the real functions; the call it got is kept for the checks.
struct RealCall { std::wstring name; DWORD access, share, disposition; const void* extra; } g_real_call;
void WINAPI fake_precise_time(LPFILETIME out) { *out = {0x1234u, 0x5678u}; }
HANDLE WINAPI fake_create_file2(LPCWSTR name, DWORD access, DWORD share, DWORD disposition,
                                LPCREATEFILE2_EXTENDED_PARAMETERS extra) {
    g_real_call = {name, access, share, disposition, extra};
    return reinterpret_cast<HANDLE>(0x77);
}

uint64_t ticks(const FILETIME& t) { return (uint64_t{t.dwHighDateTime} << 32) | t.dwLowDateTime; }

}  // namespace

void win7_import_tests() {
    namespace win7 = LazyWorks::SF2Patch::win7;
    tprintf("win7 imports\n");

    FILETIME t{};
    win7::precise_time(&fake_precise_time, &t);
    expect(t.dwLowDateTime == 0x1234u && t.dwHighDateTime == 0x5678u, "time: the real function is used when Windows has it");
    FILETIME before{}, after{};
    t = {};
    GetSystemTimeAsFileTime(&before);
    win7::precise_time(nullptr, &t);
    GetSystemTimeAsFileTime(&after);
    expect(ticks(before) <= ticks(t) && ticks(t) <= ticks(after), "time: without it, the system time");

    CREATEFILE2_EXTENDED_PARAMETERS extra{sizeof(extra)};
    const HANDLE got = win7::create_file2(&fake_create_file2, L"some name", 1, 2, 3, &extra);
    expect(got == reinterpret_cast<HANDLE>(0x77) && g_real_call.name == L"some name" && g_real_call.access == 1 &&
               g_real_call.share == 2 && g_real_call.disposition == 3 && g_real_call.extra == &extra,
           "file: the real function gets the same arguments");

    const auto dir = std::filesystem::temp_directory_path() / ("lazysf2-win7-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directories(dir);
    const std::wstring plain = (dir / L"plain.txt").wstring();
    const std::wstring temp = (dir / L"temp.txt").wstring();

    HANDLE h = win7::create_file2(nullptr, plain.c_str(), GENERIC_WRITE, FILE_SHARE_READ, CREATE_NEW, nullptr);
    DWORD n = 0;
    expect(h != INVALID_HANDLE_VALUE && WriteFile(h, "abc", 3, &n, nullptr) && n == 3, "file: without it, a new file opens for writing");
    HANDLE h2 = CreateFileW(plain.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    expect(h2 != INVALID_HANDLE_VALUE, "file: the share mode lets a reader in");
    CloseHandle(h2);
    h2 = CreateFileW(plain.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    expect(h2 == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION, "file: the share mode keeps a writer out");
    CloseHandle(h);
    h = win7::create_file2(nullptr, plain.c_str(), GENERIC_WRITE, 0, CREATE_NEW, nullptr);
    expect(h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_FILE_EXISTS, "file: the disposition and the error come through");

    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    extra = {sizeof(extra)};
    extra.dwFileAttributes = FILE_ATTRIBUTE_HIDDEN;
    extra.dwFileFlags = FILE_FLAG_DELETE_ON_CLOSE;
    extra.lpSecurityAttributes = &inherit;
    h = win7::create_file2(nullptr, temp.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ, CREATE_NEW, &extra);
    DWORD handle_flags = 0;
    expect(GetHandleInformation(h, &handle_flags) && (handle_flags & HANDLE_FLAG_INHERIT), "file: the security attributes are used");
    expect((GetFileAttributesW(temp.c_str()) & FILE_ATTRIBUTE_HIDDEN) != 0 &&
               GetFileAttributesW(temp.c_str()) != INVALID_FILE_ATTRIBUTES,
           "file: the attributes are used");
    const bool was_there = GetFileAttributesW(temp.c_str()) != INVALID_FILE_ATTRIBUTES;
    CloseHandle(h);
    expect(was_there && GetFileAttributesW(temp.c_str()) == INVALID_FILE_ATTRIBUTES, "file: the flags are used (deleted on close)");

    // Named pipes: the server sees the level that the security flags ask for.
    const std::wstring pipe_name = L"\\\\.\\pipe\\lazysf2-win7-" + std::to_wstring(GetCurrentProcessId());
    const HANDLE pipe = CreateNamedPipeW(pipe_name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE, 1, 64, 64, 0, nullptr);
    extra = {sizeof(extra)};
    extra.dwSecurityQosFlags = SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION;
    h = win7::create_file2(nullptr, pipe_name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, OPEN_EXISTING, &extra);
    char byte = 0;
    SECURITY_IMPERSONATION_LEVEL level = SecurityAnonymous;
    HANDLE token = nullptr;
    if (WriteFile(h, "x", 1, &n, nullptr) && ReadFile(pipe, &byte, 1, &n, nullptr) && ImpersonateNamedPipeClient(pipe)) {
        const bool opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token) != 0;
        RevertToSelf();
        if (opened) GetTokenInformation(token, TokenImpersonationLevel, &level, sizeof(level), &n);
    }
    expect(level == SecurityIdentification, "file: the security flags are used");
    if (token) CloseHandle(token);
    CloseHandle(h);
    CloseHandle(pipe);

    // The calls below go through the import slots, as the C++ library's own calls do.
    GetSystemTimeAsFileTime(&before);
    t = {};
    GetSystemTimePreciseAsFileTime(&t);
    expect(ticks(t) + 1'000'000 > ticks(before) && ticks(t) < ticks(before) + 100'000'000, "time: the import slot works");
    h = CreateFile2(plain.c_str(), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, nullptr);
    char text[4]{};
    expect(ReadFile(h, text, 3, &n, nullptr) && std::strcmp(text, "abc") == 0, "file: the import slot works");
    CloseHandle(h);

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}
