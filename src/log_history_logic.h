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
/// Indices of the files to delete: everything past the newest <paramref name="keep"/>, and everything older than
/// the point where the running total (newest first) passes <paramref name="max_bytes"/>. The newest file is always
/// kept. Ties in write time are ordered by name, the later name counting as newer.
/// </summary>
inline std::vector<size_t> to_prune(const std::vector<HistFile>& files, size_t keep = 10,
                                    uint64_t max_bytes = 50ull << 20) {
    std::vector<size_t> order(files.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        if (files[a].write_time != files[b].write_time) return files[a].write_time > files[b].write_time;
        return files[a].name > files[b].name;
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
