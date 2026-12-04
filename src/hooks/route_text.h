#pragma once
// Writes edited flight plans back into a mission's text (no game calls, unit tested). The file is decoded text;
// its encoding is the caller's. See route_plan.h for what a flight holds.
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "hooks/route_plan.h"

namespace LazyWorks::SF2Patch::route {

namespace text_detail {

inline std::wstring widen(const std::string& utf8) {
    std::wstring w;
    w.reserve(utf8.size());
    for (size_t i = 0; i < utf8.size();) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        if (i + len > utf8.size()) len = 1;
        uint32_t cp = len == 1 ? c : c & (0xFFu >> (len + 1));
        for (size_t j = 1; j < len; ++j) cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + j]) & 0x3F);
        if (cp >= 0x10000) {
            cp -= 0x10000;
            w.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
            w.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
        } else
            w.push_back(static_cast<wchar_t>(cp));
        i += len;
    }
    return w;
}

inline std::string fmt(const char* f, double a, double b = 0, double c = 0) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), f, a, b, c);
    return buf;
}

struct Line {
    std::wstring text, eol;
};

inline std::wstring_view trimmed(std::wstring_view s) {
    auto blank = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; };
    while (!s.empty() && blank(s.front())) s.remove_prefix(1);
    while (!s.empty() && blank(s.back())) s.remove_suffix(1);
    return s;
}

/// <summary>Lower-cased ASCII key of a "key=value" line, empty for any other line.</summary>
inline std::string key_of(std::wstring_view line) {
    line = trimmed(line);
    if (line.empty() || line.front() == L'[' || line.front() == L';') return {};
    const size_t eq = line.find(L'=');
    if (eq == std::wstring_view::npos) return {};
    std::string k;
    for (wchar_t c : trimmed(line.substr(0, eq))) k.push_back(c < 0x80 ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : '?');
    return k;
}

inline bool is_header(std::wstring_view line) {
    line = trimmed(line);
    return !line.empty() && line.front() == L'[' && line.find(L']') != std::wstring_view::npos;
}

/// <summary>The section number of an [AircraftMissionNNN] header line, or -1.</summary>
inline int section_of(std::wstring_view line) {
    line = trimmed(line);
    if (line.size() < 2 || line.front() != L'[') return -1;
    const size_t close = line.find(L']');
    if (close == std::wstring_view::npos) return -1;
    std::string name;
    for (wchar_t c : trimmed(line.substr(1, close - 1))) name.push_back(c < 0x80 ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : '?');
    return name.rfind("aircraftmission", 0) == 0 ? std::atoi(name.c_str() + 15) : -1;
}

inline std::vector<std::wstring> waypoint_lines(const Flight& f) {
    std::vector<std::wstring> out;
    for (size_t i = 0; i < f.wps.size(); ++i) {
        const Waypoint& w = f.wps[i];
        char p[16];
        std::snprintf(p, sizeof(p), "Waypoint[%02zu].", i + 1);
        const std::string pre = p;
        auto add = [&](const std::string& key, const std::string& value) { out.push_back(widen(pre + key + "=" + value)); };
        add("Command", w.command);
        add("Position", fmt("%.6f,%.6f,%.6f", w.x, w.z, w.alt));
        const float size = w.size > 0 ? w.size : w.inserted ? 1500.0f : 0.0f;
        if (size > 0) add("Size", fmt("%g", size));
        if (w.speed_tas > 0) add("Speed", fmt("%.6f", w.speed_tas));
        if (w.objective) add("Objective", "TRUE");
        if (w.loiter > 0) add("LoiterTime", fmt("%.6f", w.loiter));
        for (const auto& kv : w.extra) add(kv.first, kv.second);
    }
    return out;
}

}  // namespace text_detail

/// <summary>
/// Rewrites StartTime and the Waypoint[NN].* lines of each [AircraftMissionNNN] named by a flight in changed; every other
/// line and section is kept as it is, and so is the line ending style. A flight whose section is not in the text is ignored.
/// </summary>
inline std::wstring apply_flights(std::wstring_view msn_text, const std::vector<Flight>& changed) {
    using namespace text_detail;
    if (changed.empty()) return std::wstring(msn_text);
    const std::wstring eol = msn_text.find(L"\r\n") != std::wstring_view::npos ? L"\r\n" : L"\n";
    std::vector<Line> lines;
    for (size_t pos = 0; pos < msn_text.size();) {
        size_t nl = msn_text.find(L'\n', pos);
        const bool has_nl = nl != std::wstring_view::npos;
        if (!has_nl) nl = msn_text.size();
        Line l;
        l.text.assign(msn_text.substr(pos, nl - pos));
        if (has_nl) {
            if (!l.text.empty() && l.text.back() == L'\r') {
                l.text.pop_back();
                l.eol = L"\r\n";
            } else
                l.eol = L"\n";
        }
        lines.push_back(std::move(l));
        pos = has_nl ? nl + 1 : msn_text.size();
    }

    std::vector<Line> out;
    size_t i = 0;
    while (i < lines.size()) {
        const int sec = section_of(lines[i].text);
        const Flight* flight = nullptr;
        if (sec >= 0)
            for (const Flight& f : changed)
                if (f.section == sec) { flight = &f; break; }
        size_t end = i + 1;
        while (end < lines.size() && !is_header(lines[end].text)) ++end;
        if (!flight) {
            for (; i < end; ++i) out.push_back(std::move(lines[i]));
            continue;
        }
        const std::wstring start = widen(fmt("StartTime=%.6f", flight->start));
        const std::vector<std::wstring> block = waypoint_lines(*flight);
        const size_t first = out.size();
        out.push_back(std::move(lines[i]));
        bool wrote_block = false, wrote_start = false;
        for (size_t j = i + 1; j < end; ++j) {
            const std::string key = key_of(lines[j].text);
            if (key.rfind("waypoint[", 0) == 0) {
                if (wrote_block) continue;
                wrote_block = true;
                const std::wstring& le = lines[j].eol.empty() ? eol : lines[j].eol;
                for (const std::wstring& b : block) out.push_back({b, le});
            } else if (key == "starttime" && !wrote_start) {
                wrote_start = true;
                out.push_back({start, lines[j].eol});
            } else
                out.push_back(std::move(lines[j]));
        }
        if (!wrote_block || !wrote_start) {
            size_t at = out.size();  // after the section's last non-blank line
            while (at > first + 1 && trimmed(out[at - 1].text).empty()) --at;
            if (out[at - 1].eol.empty()) out[at - 1].eol = eol;
            std::vector<Line> add;
            if (!wrote_block)
                for (const std::wstring& b : block) add.push_back({b, eol});
            if (!wrote_start) add.push_back({start, eol});
            out.insert(out.begin() + static_cast<std::ptrdiff_t>(at), add.begin(), add.end());
        }
        i = end;
    }
    std::wstring result;
    result.reserve(msn_text.size() + 256);
    for (const Line& l : out) {
        result += l.text;
        result += l.eol;
    }
    return result;
}

}  // namespace LazyWorks::SF2Patch::route
