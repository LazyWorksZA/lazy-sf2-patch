#include "hooks/lobby_geometry.h"

#include <windows.h>

#include <atomic>
#include <cwctype>
#include <map>
#include <mutex>
#include <set>

#include "config.h"
#include "log.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr wchar_t kSection[] = L"LazySF2LobbyLayout";
constexpr int kMaxCoord = 4096;

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

std::wstring trim(const std::wstring& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::iswspace(s[b])) ++b;
    while (e > b && std::iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

/// <summary>The `key=value` lines of the section (keys lower-cased, first one wins).</summary>
std::map<std::wstring, std::wstring> read_section(const std::wstring& ini) {
    std::map<std::wstring, std::wstring> out;
    bool in = false;
    for (size_t p = 0; p < ini.size();) {
        size_t eol = ini.find(L'\n', p);
        if (eol == std::wstring::npos) eol = ini.size();
        const std::wstring line = trim(ini.substr(p, eol - p));
        p = eol + 1;
        if (line.empty() || line[0] == L';') continue;
        if (line[0] == L'[') {
            in = lower(line) == lower(std::wstring(L"[") + kSection + L"]");
            continue;
        }
        const size_t eq = line.find(L'=');
        if (!in || eq == std::wstring::npos) continue;
        out.emplace(lower(trim(line.substr(0, eq))), trim(line.substr(eq + 1)));
    }
    return out;
}

/// <summary>Exactly n comma-separated whole numbers in [lo, hi].</summary>
bool parse_list(const std::wstring& v, int n, int lo, int hi, int* out) {
    size_t p = 0;
    for (int i = 0; i < n; ++i) {
        size_t c = v.find(L',', p);
        if ((c == std::wstring::npos) != (i == n - 1)) return false;
        if (c == std::wstring::npos) c = v.size();
        const std::wstring tok = trim(v.substr(p, c - p));
        size_t d = (!tok.empty() && (tok[0] == L'-' || tok[0] == L'+')) ? 1 : 0;
        if (d >= tok.size() || tok.size() - d > 6) return false;
        long x = 0;
        for (size_t k = d; k < tok.size(); ++k) {
            if (tok[k] < L'0' || tok[k] > L'9') return false;
            x = x * 10 + (tok[k] - L'0');
        }
        if (tok[0] == L'-') x = -x;
        if (x < lo || x > hi) return false;
        out[i] = static_cast<int>(x);
        p = c + 1;
    }
    return true;
}

std::wstring list_text(const int* a, int n) {
    std::wstring s;
    for (int i = 0; i < n; ++i) s += (i ? L"," : L"") + std::to_wstring(a[i]);
    return s;
}

/// <summary>Reads each field from the section; a bad or missing one stays as it was and is listed.</summary>
struct Reader {
    std::map<std::wstring, std::wstring> kv;
    std::vector<std::wstring>* defaulted;
    const wchar_t* prefix = L"";
    template <class T>
    void fail(const wchar_t* key, T&) { if (defaulted) defaulted->push_back(std::wstring(prefix) + key); }
    const std::wstring* find(const wchar_t* key) const {
        const auto it = kv.find(lower(std::wstring(prefix) + key));
        return it == kv.end() ? nullptr : &it->second;
    }
    void operator()(const wchar_t* key, int& f) {
        int x;
        const std::wstring* v = find(key);
        if (v && parse_list(*v, 1, -kMaxCoord, kMaxCoord, &x)) f = x; else fail(key, f);
    }
    template <size_t N>
    void operator()(const wchar_t* key, int (&f)[N]) {
        int x[N];
        const std::wstring* v = find(key);
        if (v && parse_list(*v, static_cast<int>(N), -kMaxCoord, kMaxCoord, x)) { for (size_t i = 0; i < N; ++i) f[i] = x[i]; } else fail(key, f);
    }
    void operator()(const wchar_t* key, LobbyGeometry::Rect& f) {
        int x[4];
        const std::wstring* v = find(key);
        if (v && parse_list(*v, 4, -kMaxCoord, kMaxCoord, x)) f = {x[0], x[1], x[2], x[3]}; else fail(key, f);
    }
    void operator()(const wchar_t* key, uint32_t& f) {
        int x[3];
        const std::wstring* v = find(key);
        if (v && parse_list(*v, 3, 0, 255, x)) f = (static_cast<uint32_t>(x[0]) << 16) | (static_cast<uint32_t>(x[1]) << 8) | static_cast<uint32_t>(x[2]);
        else fail(key, f);
    }
};

/// <summary>Writes each field as a `Key=value` line.</summary>
struct Writer {
    std::wstring out;
    const wchar_t* prefix = L"";
    void line(const wchar_t* key, const std::wstring& v) { out += std::wstring(prefix) + key + L"=" + v + L"\r\n"; }
    void operator()(const wchar_t* key, const int& f) { line(key, std::to_wstring(f)); }
    template <size_t N>
    void operator()(const wchar_t* key, const int (&f)[N]) { line(key, list_text(f, static_cast<int>(N))); }
    void operator()(const wchar_t* key, const LobbyGeometry::Rect& f) { line(key, list_text(&f.x, 4)); }
    void operator()(const wchar_t* key, const uint32_t& f) {
        line(key, std::to_wstring((f >> 16) & 255) + L"," + std::to_wstring((f >> 8) & 255) + L"," + std::to_wstring(f & 255));
    }
};

/// <summary>Collects the keys.</summary>
struct Keys {
    std::vector<std::wstring> out;
    const wchar_t* prefix = L"";
    template <class T>
    void operator()(const wchar_t* key, const T&) { out.push_back(std::wstring(prefix) + key); }
};

// The ini key of a field is its name without the leading k.
#define LG(v, o, f) v(L"" #f + 1, o.f)

/// <summary>Calls v(key, field) for every field of g, in the order of the section.</summary>
template <class G, class V>
void walk(G& g, V& v) {
    v.prefix = L"Session";
    auto& s = g.session;
    LG(v, s, kTabY); LG(v, s, kTabFlightsX); LG(v, s, kTabPilotsX); LG(v, s, kHintX); LG(v, s, kHintY); LG(v, s, kHeadY);
    LG(v, s, kListX); LG(v, s, kListY); LG(v, s, kListW); LG(v, s, kListH); LG(v, s, kRowStep);
    LG(v, s, kColOffset); LG(v, s, kColLimit);
    LG(v, s, kPaneX); LG(v, s, kPaneTitleY); LG(v, s, kPaneInfoY); LG(v, s, kSeatY); LG(v, s, kSeatStep); LG(v, s, kSeatStatusX);
    LG(v, s, kPaneNoteY); LG(v, s, kPaneLoadoutY);
    LG(v, s, kTabRuleDy); LG(v, s, kTabRuleH); LG(v, s, kTabFlightsW); LG(v, s, kTabPilotsW); LG(v, s, kTabRule);

    v.prefix = L"";
    auto& b = g.brief;
    LG(v, b, kTopBarH); LG(v, b, kBarY); LG(v, b, kBarH); LG(v, b, kHintY); LG(v, b, kHintH);
    LG(v, b, kBarTextY); LG(v, b, kBackX); LG(v, b, kRightX);
    LG(v, b, kMissionX); LG(v, b, kMissionY); LG(v, b, kHintTextX); LG(v, b, kHintTextY);
    LG(v, b, kTopBar); LG(v, b, kBar); LG(v, b, kHintStrip);
    LG(v, b, kTabX); LG(v, b, kTabY); LG(v, b, kTabStepX); LG(v, b, kTabStepY); LG(v, b, kTabW); LG(v, b, kTabH); LG(v, b, kTabTextDx); LG(v, b, kTabTextDy);
    LG(v, b, kToolY); LG(v, b, kToolSize); LG(v, b, kToolIcon); LG(v, b, kToolX); LG(v, b, kToolbar); LG(v, b, kMap); LG(v, b, kMapFrame);
    LG(v, b, kColX); LG(v, b, kColW); LG(v, b, kPadX); LG(v, b, kFlights);
    LG(v, b, kFlightHeadY); LG(v, b, kFlightRuleY); LG(v, b, kFlightY); LG(v, b, kFlightStep); LG(v, b, kFlightTextDy);
    LG(v, b, kFlightNameX); LG(v, b, kFlightTakeoffX); LG(v, b, kFlightTotX); LG(v, b, kFlightClickX); LG(v, b, kPerfY);
    LG(v, b, kLegs);
    LG(v, b, kLegHeadY); LG(v, b, kLegRuleY); LG(v, b, kLegY); LG(v, b, kLegStep); LG(v, b, kLegTextDy);
    LG(v, b, kLegNameX); LG(v, b, kLegSpeedX); LG(v, b, kLegAltX); LG(v, b, kLegArriveX);
    LG(v, b, kLegClickX); LG(v, b, kScrollY); LG(v, b, kRangeX); LG(v, b, kScrollBarW);
    LG(v, b, kLegRowsBox); LG(v, b, kScrollRow); LG(v, b, kReasonBox);
    LG(v, b, kReasonX); LG(v, b, kReasonY); LG(v, b, kReasonStep);
    LG(v, b, kRowInset); LG(v, b, kRowGap); LG(v, b, kSwatchW); LG(v, b, kSwatchH); LG(v, b, kSwatchDy); LG(v, b, kHintChars);
    LG(v, b, kLoadoutBox); LG(v, b, kChangesBox);
    LG(v, b, kModal); LG(v, b, kModalTitleX); LG(v, b, kModalTitleY); LG(v, b, kModalSubX);
    LG(v, b, kModalFieldY); LG(v, b, kModalFieldStep);
    LG(v, b, kModalLabelX); LG(v, b, kModalInputX); LG(v, b, kModalInputW); LG(v, b, kModalInputH); LG(v, b, kModalUnitX);
    LG(v, b, kModalEffectY); LG(v, b, kModalEffectStep); LG(v, b, kModalNoteY); LG(v, b, kModalNoteStep);
    LG(v, b, kModalButtonY); LG(v, b, kModalButton); LG(v, b, kModalCloseX); LG(v, b, kModalAcceptX);
    LG(v, b, kModalLabelDy); LG(v, b, kModalInputDy); LG(v, b, kModalSubDy); LG(v, b, kModalCruiseDx); LG(v, b, kModalCloseIcon); LG(v, b, kModalAcceptIcon);
    LG(v, b, kModalTitleChars); LG(v, b, kModalErrorChars);
    LG(v, b, kModalApplyY); LG(v, b, kModalTickDx); LG(v, b, kModalErrorX); LG(v, b, kModalResetX);
    LG(v, b, kChangesModal); LG(v, b, kChangesTitleX); LG(v, b, kChangesTitleY); LG(v, b, kChangesSubX);
    LG(v, b, kChangesRowY); LG(v, b, kChangesRowStep); LG(v, b, kChangesRowDy); LG(v, b, kChangesTextX); LG(v, b, kChangesUndoX);
    LG(v, b, kChangesScrollY); LG(v, b, kChangesUpX); LG(v, b, kChangesDownX); LG(v, b, kChangesRangeX);
    LG(v, b, kChangesCloseX); LG(v, b, kChangesErrorX);

    auto& d = g.deco;
    LG(v, d, kBack); LG(v, d, kPanel); LG(v, d, kEdge); LG(v, d, kAmber); LG(v, d, kAmberFill); LG(v, d, kBarBack); LG(v, d, kGood);
    LG(v, d, kWarn); LG(v, d, kTab);
    LG(v, d, kTextSelected); LG(v, d, kTextRed); LG(v, d, kTextDefault);
    LG(v, d, kMapFrameColour); LG(v, d, kBlackBar); LG(v, d, kIssueFill); LG(v, d, kIssueEdge);
}

#undef LG

LobbyGeometry& geometry_store() {
    static LobbyGeometry g;
    return g;
}

}  // namespace

LobbyGeometry parse_lobby_geometry(const std::wstring& ini, std::vector<std::wstring>* defaulted) {
    LobbyGeometry g;
    Reader r{read_section(ini), defaulted};
    walk(g, r);
    return g;
}

bool lobby_geometry_has_section(const std::wstring& ini) {
    const std::wstring want = lower(std::wstring(L"[") + kSection + L"]");
    for (size_t p = 0; p < ini.size();) {
        size_t eol = ini.find(L'\n', p);
        if (eol == std::wstring::npos) eol = ini.size();
        const std::wstring line = trim(ini.substr(p, eol - p));
        p = eol + 1;
        if (lower(line) == want) return true;
    }
    return false;
}

std::vector<std::wstring> lobby_geometry_keys() {
    const LobbyGeometry g;
    Keys k;
    walk(g, k);
    return k.out;
}

std::wstring lobby_geometry_section(const LobbyGeometry& g) {
    Writer w;
    w.out = std::wstring(L"[") + kSection + L"]\r\n";
    walk(g, w);
    return w.out;
}

namespace {
std::atomic<bool> g_layout_ready{false};
}  // namespace

const LobbyGeometry& lobby_geometry() {
    lobby_layout_ensure();
    return geometry_store();
}
void set_lobby_geometry(const LobbyGeometry& g) {
    geometry_store() = g;
    g_layout_ready = true;  // a splice has set the layout: the first-use read is not needed
}

LobbyLayout lobby_layout_resolve(const std::vector<uint8_t>* override_file, std::vector<std::wstring>* defaulted) {
    LobbyLayout out;
    // The splice's own checks, against a stock-like MenuSystem.ini (it has [SystemPopupMenu]) and a mod path of a typical length.
    static const std::wstring kDll = L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Strike Fighters 2\\winmm.dll";
    auto accept = [&](const std::wstring& ini, std::wstring* why) {
        std::wstring text = L"[SystemPopupMenu]\r\n";
        LobbyItemNumbers items;
        if (!splice_lobby_screen(text, kDll, ini, &items, why, false)) return false;
        out.items = items;
        out.ini = ini;
        return true;
    };
    std::wstring why;
    bool used = false;
    if (override_file) {
        std::wstring raw;
        if (!lobby_ini_decode(*override_file, raw)) why = L"the file is empty or not valid text";
        else used = accept(lobby_ini_prepare(raw), &why);
        if (!used && why.empty()) why = L"the file is not usable";
    }
    out.from_file = used;
    if (!used) {
        out.failure = why;
        const std::wstring def = lobby_ini_prepare(lobby_ini_default());
        if (!accept(def, nullptr)) {  // cannot happen: the built-in ini splices
            resolve_lobby_items(def, out.items, nullptr);
            out.ini = def;
        }
    }
    out.geometry = parse_lobby_geometry(out.ini, defaulted);
    return out;
}

OverrideRead read_lobby_override(std::vector<uint8_t>& bytes, std::wstring& why) {
    const std::wstring dir = config::game_data_dir();  // the shell: fine here, once per read
    if (dir.empty()) return OverrideRead::Absent;
    const HANDLE h = CreateFileW((dir + L"\\Menu\\LazySF2Lobby.ini").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                 OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return OverrideRead::Absent;
    LARGE_INTEGER size{};
    DWORD got = 0;
    OverrideRead r = OverrideRead::Ok;
    if (!GetFileSizeEx(h, &size) || size.QuadPart > (1 << 20)) {
        why = L"the file is too large or unreadable";
        r = OverrideRead::Failed;
    } else {
        bytes.resize(static_cast<size_t>(size.QuadPart));
        if (!bytes.empty() && (!ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) || got != bytes.size())) {
            why = L"the file could not be read";
            r = OverrideRead::Failed;
        }
    }
    CloseHandle(h);
    return r;
}

void log_lobby_override_failure(const std::wstring& why) {
    static std::wstring last_failure;  // menu thread; MenuSystem.ini is read on every return to the menus
    if (why.empty()) {  // a good file ends the last reason
        last_failure.clear();
        return;
    }
    if (why != last_failure) LOG("menu: LazySF2Lobby.ini in the mod Menu folder not used: %ls; using the built-in layout", why.c_str());
    last_failure = why;
}

void log_lobby_layout_source(bool from_file) {
    static int last_source = -1;  // menu thread
    if (last_source != (from_file ? 1 : 0)) {
        last_source = from_file ? 1 : 0;
        LOG("menu: lobby layout from %s", from_file ? "the mod Menu folder" : "the built-in default");
    }
}

void set_lobby_geometry_from(const std::wstring& ini) {
    static std::set<std::wstring> logged;  // menu thread
    std::vector<std::wstring> defaulted;
    set_lobby_geometry(parse_lobby_geometry(ini, &defaulted));
    if (!lobby_geometry_has_section(ini)) {  // an override without the section: one line, not one per key
        static bool logged_section = false;
        if (!logged_section) LOG("menu: lobby layout section missing, built-in sizes used");
        logged_section = true;
        return;
    }
    for (const std::wstring& key : defaulted) {
        if (logged.insert(key).second) LOG("menu: lobby layout key %ls missing or bad, default used", key.c_str());
    }
}

void lobby_layout_ensure() {
    static std::once_flag once;
    if (g_layout_ready) return;
    std::call_once(once, [] {
        if (g_layout_ready) return;
        std::vector<uint8_t> bytes;
        std::wstring why;
        const OverrideRead r = read_lobby_override(bytes, why);
        const LobbyLayout l = lobby_layout_resolve(r == OverrideRead::Ok ? &bytes : nullptr);
        if (r == OverrideRead::Failed) log_lobby_override_failure(why);
        else if (r == OverrideRead::Ok && !l.from_file) log_lobby_override_failure(l.failure);
        set_lobby_items(l.items);
        set_lobby_geometry_from(l.ini);  // sets g_layout_ready
        log_lobby_layout_source(l.from_file);
    });
}

namespace {
const bool g_registered = (set_lobby_layout_loader(&lobby_layout_ensure), true);
}  // namespace

}  // namespace LazyWorks::SF2Patch::hooks
