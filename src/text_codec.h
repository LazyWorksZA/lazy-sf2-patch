#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace LazyWorks::SF2Patch::text {

namespace detail {

/// <summary>Windows-1252 0x80-0x9F as Unicode; the five bytes with no letter keep their own value.</summary>
inline constexpr uint16_t kCp1252High[32] = {
    0x20ac, 0x81,   0x201a, 0x192,  0x201e, 0x2026, 0x2020, 0x2021, 0x2c6,  0x2030, 0x160,  0x2039, 0x152,  0x8d,   0x17d,  0x8f,
    0x90,   0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x2dc,  0x2122, 0x161,  0x203a, 0x153,  0x9d,   0x17e,  0x178};

inline void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

}  // namespace detail

/// <summary>UTF-8 to UTF-16. A byte that is not part of a valid sequence (overlong, surrogate, above U+10FFFF, cut or
/// stray) is taken as one Latin-1 character.</summary>
inline std::wstring utf8_to_wide(std::string_view s) {
    std::wstring w;
    w.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const auto b = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
        const unsigned c = b(i);
        const size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        bool ok = len > 0 && i + len <= s.size();
        for (size_t j = 1; ok && j < len; ++j) ok = (b(i + j) & 0xC0) == 0x80;
        uint32_t cp = c;
        if (ok && len > 1) {
            cp = c & (0x7Fu >> len);
            for (size_t j = 1; j < len; ++j) cp = (cp << 6) | (b(i + j) & 0x3Fu);
            static constexpr uint32_t kMin[5] = {0, 0, 0x80, 0x800, 0x10000};
            ok = cp >= kMin[len] && cp <= 0x10FFFF && (cp < 0xD800 || cp > 0xDFFF);
        }
        if (!ok) {
            w += static_cast<wchar_t>(c);
            ++i;
            continue;
        }
        if (cp >= 0x10000) {
            w += static_cast<wchar_t>(0xD800 + ((cp - 0x10000) >> 10));
            w += static_cast<wchar_t>(0xDC00 + ((cp - 0x10000) & 0x3FF));
        } else {
            w += static_cast<wchar_t>(cp);
        }
        i += len;
    }
    return w;
}

/// <summary>UTF-16 to UTF-8. A valid surrogate pair becomes one 4-byte sequence; a lone surrogate becomes U+FFFD.</summary>
inline std::string wide_to_utf8(std::wstring_view w) {
    std::string out;
    out.reserve(w.size());
    for (size_t i = 0; i < w.size(); ++i) {
        uint32_t cp = static_cast<uint16_t>(w[i]);
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < w.size() && static_cast<uint16_t>(w[i + 1]) >= 0xDC00 &&
            static_cast<uint16_t>(w[i + 1]) < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (static_cast<uint16_t>(w[i + 1]) - 0xDC00);
            ++i;
        } else if (cp >= 0xD800 && cp < 0xE000) {
            cp = 0xFFFD;
        }
        detail::append_utf8(out, cp);
    }
    return out;
}

/// <summary>Windows-1252 bytes to UTF-8.</summary>
inline std::string cp1252_to_utf8(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        detail::append_utf8(out, c >= 0x80 && c < 0xA0 ? detail::kCp1252High[c - 0x80] : c);
    }
    return out;
}

}  // namespace LazyWorks::SF2Patch::text
