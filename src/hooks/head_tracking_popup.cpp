// The Head Tracking popup (Options > Controls > Head Tracking...): cockpit FOV and Pilot Twist settings.
// See lazy-sf2-recon: recon-notes §42, §45.6.
#include <windows.h>

#include <cmath>
#include <cwchar>
#include <string>

#include "config.h"
#include "hooks/head_fov_logic.h"
#include "hooks/head_tracking_fields.h"
#include "hooks/hooks.h"
#include "hooks/mod_screen.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

namespace ms = mod_screen;
namespace ht = head_tracking;

constexpr wchar_t kSection[] = L"LazyHeadTrackingPopup";

// Item numbers (the MenuItemNNN of the popup section).
constexpr int kRows = 7;
constexpr int kLabel0 = 3, kEdit0 = 10, kUnit0 = 17, kMessage = 24, kStock = 25, kAccept = 26, kCancel = 27;
constexpr int kRowY[kRows] = {95, 130, 165, 200, 235, 285, 320};
constexpr const wchar_t* kLabels[kRows] = {L"Min FOV", L"Default FOV", L"Max FOV", L"FOV follow speed",
                                           L"Dead zone", L"Pilot Twist angle", L"Pilot Twist lean"};
constexpr const wchar_t* kUnits[kRows] = {L"deg", L"deg", L"deg", L"deg/s (0 = instant)", L"% (0 = none)", L"deg", L"cm"};
constexpr const wchar_t* kHintKeys[kRows] = {L"TXT_LAZY_HT_MIN_INFO",  L"TXT_LAZY_HT_DEF_INFO",   L"TXT_LAZY_HT_MAX_INFO",
                                             L"TXT_LAZY_HT_SPEED_INFO", L"TXT_LAZY_HT_DEAD_INFO", L"TXT_LAZY_HT_ANGLE_INFO",
                                             L"TXT_LAZY_HT_LEAN_INFO"};
// One line, at most 80 characters.
constexpr const wchar_t* kHints[kRows] = {
    L"Narrowest view, reached leaning forward (screen degrees, 10 to 150).",
    L"The view with your head at rest (screen degrees, 10 to 150).",
    L"Widest view, reached leaning back (screen degrees, 10 to 150).",
    L"How fast the view zooms, in degrees a second. 0 follows at once.",
    L"Share of the lean range around rest that does not zoom (0 to 20).",
    L"Extra turn when you look far behind (0 to 45 degrees).",
    L"Lean when you look far behind (0 to 6 cm)."};

/// Adds a TEXT item. Width and Height size its text box; without them long lines are cut off.
void add_text(std::wstring& ini, int n, const wchar_t* setting, const wchar_t* str, int x, int y, int width,
              int height = 24) {
    wchar_t buf[320];
    swprintf_s(buf,
               L"[LazyHtItem%02d]\nMenuItemType=TEXT\nTextSetting=%ls\nTextStringID=%ls\nTextPosition=%d,%d\n"
               L"Width=%d\nHeight=%d\n\n",
               n, setting, str, x, y, width, height);
    ini += buf;
}

void add_edit(std::wstring& ini, int n, const wchar_t* hint, int y) {
    wchar_t buf[320];
    swprintf_s(buf,
               L"[LazyHtItem%02d]\nMenuItemType=EDIT\nPosition=230,%d\nWidth=70\nHeight=22\n"
               L"EditFieldSetting=EditFieldSetting\nTextBufferSize=5\nNumberOnly=FALSE\nTabSelectable=TRUE\n"
               L"DefaultTextStringID=\nInfoTextSetting=InfoTextSetting\nInfoTextStringID=%ls\n\n",
               n, y - 3, hint);
    ini += buf;
}

void add_button(std::wstring& ini, int n, const wchar_t* str, int x, int y) {
    wchar_t buf[320];
    swprintf_s(buf,
               L"[LazyHtItem%02d]\nMenuItemType=TEXTBUTTON\nDestinationMenu=\n"
               L"TextSetting=MediumTextLeft\nButtonSetting=MenuButtonSetting\nTextStringID=%ls\nTextPosition=%d,%d\n\n",
               n, str, x, y);
    ini += buf;
}

void add_font(std::wstring& ini, const wchar_t* name, int size, bool bold, const wchar_t* color) {
    wchar_t buf[320];
    swprintf_s(buf,
               L"[%ls]\nTextFontName=Arial\nTextSize=%d\nTextBold=%ls\nTextItalic=FALSE\nTextUnderline=FALSE\n"
               L"TextStrikeOut=FALSE\nTextShadow=FALSE\nHorizontalAlignment=LEFT\nVerticalAlignment=TOP\n"
               L"ForegroundColor=%ls\nTransparentBackground=TRUE\n\n",
               name, size, bold ? L"TRUE" : L"FALSE", color);
    ini += buf;
}

std::wstring build_ini() {
    std::wstring ini =
        L"[LazyHeadTrackingPopup]\nMenuType=POPUP_MENU\nHasBackground=TRUE\nBackgroundImage=menuback1.tga\n";
    for (int i = 1; i <= kCancel; ++i) {
        wchar_t line[64];
        swprintf_s(line, L"MenuItem%03d=LazyHtItem%02d\n", i, i);
        ini += line;
    }
    ini += L"Position=262,159\nWidth=500\nHeight=450\nMouseAnimation=MouseAnimation\nTextFilename=NetworkConnectScreen.str\n\n";
    add_font(ini, L"LazyHtTitle", 24, true, L"230,232,235");
    add_font(ini, L"LazyHtText", 16, false, L"230,232,235");
    add_font(ini, L"LazyHtMuted", 16, false, L"184,192,201");
    add_font(ini, L"LazyHtWarn", 16, false, L"240,168,160");
    add_text(ini, 1, L"LazyHtTitle", L"HEAD TRACKING", 20, 20, 460, 32);
    add_text(ini, 2, L"LazyHtMuted", L"Lean forward to zoom in, back to zoom out.", 20, 55, 460);
    for (int r = 0; r < kRows; ++r) {
        add_text(ini, kLabel0 + r, L"LazyHtText", kLabels[r], 20, kRowY[r], 200);
        add_edit(ini, kEdit0 + r, kHintKeys[r], kRowY[r]);
        add_text(ini, kUnit0 + r, L"LazyHtMuted", kUnits[r], 310, kRowY[r], 170);
    }
    add_text(ini, kMessage, L"LazyHtWarn", L"-", 20, 370, 460);
    add_button(ini, kStock, L"Stock values", 90, 410);
    add_button(ini, kAccept, L"Accept", 300, 410);
    add_button(ini, kCancel, L"Cancel", 420, 410);
    return ini;
}

class Popup final : public ms::Popup {
public:
    void opened() override {
        const auto fov = config::head_fov();
        fill(fov ? *fov : head_fov::stock_settings(config::aspect_ratio()),
             static_cast<int>(std::lround(config::pilot_twist_angle_peek())),
             static_cast<int>(std::lround(config::pilot_twist_lean_peek())));
        ms::text_set(kMessage, L"");
    }

    void clicked(int item) override {
        if (item == kStock) {
            fill(head_fov::stock_settings(config::aspect_ratio()),
                 static_cast<int>(std::lround(config::pilot_twist_angle_peek())),
                 static_cast<int>(std::lround(config::pilot_twist_lean_peek())));
            ms::text_set(kMessage, L"");
        } else if (item == kAccept) {
            accept();
        } else if (item == kCancel) {
            ms::close();
        }
    }

    void closed() override {}

private:
    static void fill(const head_fov::Settings& s, int angle, int lean) {
        const ht::Fields f = ht::format(s, angle, lean);
        const std::wstring* v[kRows] = {&f.min, &f.def, &f.max, &f.speed, &f.dead_zone, &f.angle, &f.lean};
        for (int r = 0; r < kRows; ++r) ms::edit_set(kEdit0 + r, *v[r]);
    }

    static void accept() {
        ht::Fields f;
        std::wstring* v[kRows] = {&f.min, &f.def, &f.max, &f.speed, &f.dead_zone, &f.angle, &f.lean};
        for (int r = 0; r < kRows; ++r) ms::edit_get(kEdit0 + r, *v[r]);
        ht::Parsed p{};
        std::wstring why;
        if (!ht::parse(f, p, why)) {
            ms::text_set(kMessage, why);
            return;
        }
        config::set_head_fov(p.fov);
        config::set_pilot_twist_angle(p.angle);
        config::set_pilot_twist_lean(p.lean);
        LOG("head tracking: popup accepted FOV %d/%d/%d speed %d dead zone %d, twist angle %d lean %d", p.fov.min_deg,
            p.fov.default_deg, p.fov.max_deg, p.fov.speed, p.fov.dead_zone, p.angle, p.lean);
        ms::close();
    }
};

Popup g_popup;

}  // namespace

void install_head_tracking_popup() {
    static const std::wstring ini = build_ini();
    ms::register_popup(kSection, ini.c_str(), &g_popup);
}

const wchar_t* head_tracking_text(const wchar_t* key) {
    if (!key) return nullptr;
    if (wcscmp(key, L"TXT_LAZY_HEAD_TRACKING_INFO") == 0) return L"Set zoom-on-lean FOV and Pilot Twist for head trackers.";
    for (int r = 0; r < kRows; ++r)
        if (wcscmp(key, kHintKeys[r]) == 0) return kHints[r];
    return nullptr;
}

bool head_tracking_open(void* page) {
    if (!page) return false;
    return ms::open(*reinterpret_cast<void**>(static_cast<char*>(page) + 0xc), kSection);
}

}  // namespace LazyWorks::SF2Patch::hooks
