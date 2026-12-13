#pragma once
// Pure text part of the Aircraft Draw Range row on the Graphics page. No game includes. Unit tested in tests/net_tests.cpp.

#include <cstdio>
#include <string>

namespace LazyWorks::SF2Patch::hooks {

constexpr wchar_t kAircraftRangeHintKey[] = L"TXT_LAZY_AIRCRAFTRANGE_INFO";

/// <summary>Adds the Aircraft Draw Range list and its label to [GraphicsOptionsSubMenu] after the Draw Range row (y = 495,
/// below the fold of the scroll pane). Returns the list's control ID (the label is that + 1), or 0 when the page is not as
/// expected or the row exists, and the text is left unchanged.</summary>
inline int splice_aircraft_range_row(std::wstring& text) {
    constexpr wchar_t kHeader[] = L"[GraphicsOptionsSubMenu]";
    if (text.find(L"[AircraftRangeList]") != std::wstring::npos) return 0;
    const size_t sec = text.find(kHeader);
    if (sec == std::wstring::npos) return 0;
    size_t body = text.find(L'\n', sec);
    if (body == std::wstring::npos) return 0;
    ++body;
    size_t end = text.find(L"\n[", body);
    end = (end == std::wstring::npos) ? text.size() : end + 1;

    int max_id = 0;
    for (size_t p = text.find(L"MenuItem", body); p != std::wstring::npos && p < end; p = text.find(L"MenuItem", p + 8)) {
        if (p > 0 && text[p - 1] != L'\n') continue;
        int id = 0;
        if (swscanf_s(text.c_str() + p, L"MenuItem%d=", &id) == 1 && id > max_id) max_id = id;
    }
    if (max_id <= 0 || max_id > 996) return 0;
    const int id = max_id + 1;

    if (end == text.size() && text.back() != L'\n') {
        text += L"\r\n";
        end = text.size();
    }
    wchar_t items[128];
    swprintf_s(items, L"MenuItem%03d=AircraftRangeList\r\nMenuItem%03d=AircraftRangeText\r\n", id, id + 1);
    text.insert(end, items);
    if (text.back() != L'\n') text += L"\r\n";
    text +=
        L"\r\n"
        L"[AircraftRangeList]\r\n"
        L"MenuItemType=LIST\r\n"
        L"Position=200,495\r\n"
        L"Width=240\r\n"
        L"Height=22\r\n"
        L"ListFieldSetting=MediumListField\r\n"
        L"DropDownListSize=10\r\n"
        L"InfoTextSetting=InfoTextSetting\r\n"
        L"InfoTextStringID=TXT_LAZY_AIRCRAFTRANGE_INFO\r\n"
        L"\r\n"
        L"[AircraftRangeText]\r\n"
        L"MenuItemType=TEXT\r\n"
        L"TextSetting=MediumTextLeft\r\n"
        L"TextStringID=Aircraft Draw Range\r\n"
        L"TextPosition=0,498\r\n";
    return id;
}

}  // namespace LazyWorks::SF2Patch::hooks
