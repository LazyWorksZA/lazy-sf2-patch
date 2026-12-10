#pragma once

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <numeric>
#include <string>
#include <vector>

namespace LazyWorks::SF2Patch::log {

struct HistFile {
    std::wstring name;
    uint64_t bytes = 0;
    uint64_t write_time = 0;
};

/// <summary>History file name <c>lazysf2-YYYYMMDD-HHMMSS.log</c> from a (local) time.</summary>
inline std::wstring history_name(const SYSTEMTIME& st) {
    wchar_t buf[48];
    swprintf_s(buf, L"lazysf2-%04u%02u%02u-%02u%02u%02u.log", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
               st.wSecond);
    return buf;
}

/// <summary>
/// Splits a name of the exact shape <c>lazysf2-YYYYMMDD-HHMMSS[-N].log</c> into its stem (up to the seconds) and
/// collision number (1 without a suffix, N from 2 up). False for any other name.
/// </summary>
inline bool parse_history_name(const std::wstring& name, std::wstring* stem = nullptr, unsigned* n = nullptr) {
    static constexpr size_t kStem = 23;  // "lazysf2-YYYYMMDD-HHMMSS"
    if (name.size() < kStem + 4 || name.compare(0, 8, L"lazysf2-") != 0 || name.compare(name.size() - 4, 4, L".log") != 0) {
        return false;
    }
    for (size_t i = 8; i < kStem; ++i) {
        const wchar_t c = name[i];
        if (i == 16 ? c != L'-' : (c < L'0' || c > L'9')) return false;
    }
    unsigned num = 1;
    const size_t rest = name.size() - 4 - kStem;
    if (rest != 0) {
        if (rest < 2 || rest > 3 || name[kStem] != L'-') return false;
        num = 0;
        for (size_t i = kStem + 1; i < name.size() - 4; ++i) {
            if (name[i] < L'0' || name[i] > L'9') return false;
            num = num * 10 + static_cast<unsigned>(name[i] - L'0');
        }
        if (num < 2) return false;
    }
    if (stem) *stem = name.substr(0, kStem);
    if (n) *n = num;
    return true;
}

/// <summary>True when <paramref name="a"/> ranks newer than <paramref name="b"/> by name (stem, then collision number).</summary>
inline bool history_name_newer(const std::wstring& a, const std::wstring& b) {
    std::wstring sa, sb;
    unsigned na = 0, nb = 0;
    if (parse_history_name(a, &sa, &na) && parse_history_name(b, &sb, &nb)) {
        if (sa != sb) return sa > sb;
        return na > nb;
    }
    return a > b;
}

/// <summary>
/// Indices of the files to delete: everything past the newest <paramref name="keep"/>, and everything older than
/// the point where the running total (newest first) passes <paramref name="max_bytes"/>. The newest file is always
/// kept. Ties in write time are ordered by name, the later name (or higher collision number) counting as newer.
/// </summary>
inline std::vector<size_t> to_prune(const std::vector<HistFile>& files, size_t keep = 10,
                                    uint64_t max_bytes = 50ull << 20) {
    std::vector<size_t> order(files.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        if (files[a].write_time != files[b].write_time) return files[a].write_time > files[b].write_time;
        return history_name_newer(files[a].name, files[b].name);
    });
    std::vector<size_t> out;
    uint64_t total = 0;
    bool dropping = false;
    for (size_t i = 0; i < order.size(); ++i) {
        const HistFile& f = files[order[i]];
        if (!dropping && i > 0 && (i >= keep || total + f.bytes > max_bytes)) dropping = true;
        if (dropping) {
            out.push_back(order[i]);
        } else {
            total += f.bytes;
        }
    }
    return out;
}

}  // namespace LazyWorks::SF2Patch::log
