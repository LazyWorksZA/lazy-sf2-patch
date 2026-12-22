#pragma once

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

// The pieces of the shared log (ticket 05, step 3): who truncates and who appends, one-line formatting that cuts instead of
// splitting, and writes that put every whole line at the end of the file. Header only so the tests use the real code.
namespace LazyWorks::SF2Patch::log {

/// <summary>Name of the process environment variable that publishes the log path to the other modules of this process.</summary>
inline constexpr wchar_t kLogPathVar[] = L"LAZYSF2_LOG_PATH";

/// <summary>What the first opener publishes: "&lt;pid&gt;|&lt;path&gt;". The pid is there because a child process inherits the environment.</summary>
inline std::wstring make_env_value(DWORD pid, const std::wstring& path) { return std::to_wstring(pid) + L"|" + path; }

struct OpenDecision {
    bool append = false;  // false: this opener truncates and publishes
    std::wstring path;    // the file to append to, when append is set
};

/// <summary>
/// Truncate or append. Append only for a well-formed value that carries this process id, whose file still exists; anything
/// else (no value, no bar, a non-numeric or foreign pid, an empty path, a missing file) counts as absent.
/// </summary>
template <class Exists>
OpenDecision decide_open(std::wstring_view env, DWORD pid, Exists&& exists) {
    OpenDecision d;
    const size_t bar = env.find(L'|');
    if (bar == std::wstring_view::npos || bar == 0 || bar + 1 >= env.size()) return d;
    unsigned long long v = 0;
    for (size_t i = 0; i < bar; ++i) {
        if (env[i] < L'0' || env[i] > L'9' || i > 10) return d;
        v = v * 10 + static_cast<unsigned>(env[i] - L'0');
    }
    if (v != pid) return d;
    std::wstring path(env.substr(bar + 1));
    if (!exists(path)) return d;
    d.append = true;
    d.path = std::move(path);
    return d;
}

/// <summary>
/// Formats "hh:mm:ss.mmm [tid] text\r\n" into buf (cap bytes, no terminator needed). Lines end in CRLF, as the CRT's text
/// mode wrote them: a bare newline inside the text becomes CRLF too (a CRLF already there stays one pair). A line that does not
/// fit is cut and still ends in one CRLF, never split: a cut never leaves a lone CR. Returns the length, CRLF included.
/// </summary>
inline size_t format_line_v(char* buf, size_t cap, const SYSTEMTIME& t, unsigned long tid, const char* fmt, va_list args) {
    if (cap < 3) return 0;
    const size_t room = cap - 2;  // the text, before the closing CRLF
    int n = std::snprintf(buf, room + 1, "%02u:%02u:%02u.%03u [%5lu] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, tid);
    size_t len = n < 0 ? 0 : (static_cast<size_t>(n) > room ? room : static_cast<size_t>(n));
    bool cut = n >= 0 && static_cast<size_t>(n) > room;
    if (len < room) {
        n = std::vsnprintf(buf + len, room + 1 - len, fmt, args);
        if (n > 0) {
            cut = static_cast<size_t>(n) > room - len;
            len += cut ? room - len : static_cast<size_t>(n);
        }
    }
    // Count how much of the text fits once its bare newlines grow to CRLF (room bytes at most), then expand from the back.
    const auto bare = [&](size_t i) { return buf[i] == '\n' && (i == 0 || buf[i - 1] != '\r'); };
    size_t kept = 0, out = 0;
    for (; kept < len; ++kept) {
        const size_t add = bare(kept) ? 2 : 1;
        if (out + add > room) break;
        out += add;
    }
    if ((cut || kept < len) && kept > 0 && buf[kept - 1] == '\r') {  // cut between the halves of a CRLF: drop the CR
        --kept;
        --out;
    }
    if (out != kept) {
        size_t j = out;
        for (size_t i = kept; i-- > 0;) {
            if (bare(i)) {
                buf[--j] = '\n';
                buf[--j] = '\r';
            } else {
                buf[--j] = buf[i];
            }
        }
    }
    buf[out++] = '\r';
    buf[out++] = '\n';
    return out;
}

/// <summary>text with every bare newline turned into CRLF (a CRLF already there is kept as one pair).</summary>
inline std::string to_crlf(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r')) out += '\r';
        out += text[i];
    }
    return out;
}

inline size_t format_line_args(char* buf, size_t cap, const SYSTEMTIME& t, unsigned long tid, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const size_t n = format_line_v(buf, cap, t, tid, fmt, args);
    va_end(args);
    return n;
}

/// <summary>
/// Opens path for appending only: no FILE_WRITE_DATA, so the kernel puts every WriteFile at the current end of the file, whichever
/// handle wrote last. Others may read and write it meanwhile (a player tailing the log, another module).
/// </summary>
inline HANDLE open_append(const wchar_t* path) {
    return CreateFileW(path, FILE_APPEND_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
}

/// <summary>Empties (or creates) path, then opens it as open_append does. INVALID_HANDLE_VALUE with the error from the failing step.</summary>
inline HANDLE create_truncated_append(const wchar_t* path) {
    HANDLE t = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (t == INVALID_HANDLE_VALUE) return t;
    CloseHandle(t);
    return open_append(path);
}

/// <summary>One WriteFile for the whole buffer: it is in the file (the OS cache, so it survives a crash of this process) when this returns.</summary>
inline bool write_whole(HANDLE h, const char* data, size_t len) {
    DWORD done = 0;
    return WriteFile(h, data, static_cast<DWORD>(len), &done, nullptr) && done == len;
}

}  // namespace LazyWorks::SF2Patch::log
