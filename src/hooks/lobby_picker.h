#pragma once
// The lobby's seat picker with no game calls (unit tested): what the Flights and Pilots lists, the seats pane and the
// status words show, from the roster (who holds which seat) and the shared mission file's flight facts.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks::picker {

inline constexpr int kColumns = 5;
inline constexpr int kSeatRows = net::kSeatMembers;  // the seats pane: the first four members of a flight
// Characters that fit the left column (x 108 to the list at 380) and the seat label before its status (x 290), Arial 16.
inline constexpr size_t kPaneChars = 36, kLabelChars = 24, kTitleChars = 24;

enum class Tab { Flights, Pilots };

/// <summary>UTF-8 (what the ini parser and the wire give) to UTF-16; a byte that is not valid UTF-8 is taken as Latin-1.</summary>
inline std::wstring wide(const std::string& s) {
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

/// <summary>A cell's text cut to n characters (the last one a dot when something was cut).</summary>
inline std::wstring fit(const std::wstring& s, size_t n) {
    if (s.size() <= n) return s;
    return n < 2 ? s.substr(0, n) : s.substr(0, n - 1) + L".";
}

/// <summary>A MissionType as the briefing words it; a name this table lacks is shown as written (underscores as spaces).</summary>
inline std::string task_text(const char* raw) {
    static const struct {
        const char* key;
        const char* text;
    } kTasks[] = {{"SWEEP", "Sweep"},         {"CAP", "CAP"},           {"INTERCEPT", "Intercept"}, {"ESCORT", "Escort"},
                  {"STRIKE", "Strike"},       {"CAS", "CAS"},           {"SEAD", "SEAD"},           {"ARMED_RECON", "Armed recon"},
                  {"ANTI_SHIP", "Anti-ship"}, {"ANTI_SUB", "Anti-sub"}, {"FAC", "FAC"},             {"RECON", "Recon"},
                  {"TRANSPORT", "Transport"}, {"AIR_ASSAULT", "Air assault"}, {"TRANSFER", "Transfer"}};
    std::string up;
    for (const char* p = raw; p && *p; ++p) up += static_cast<char>(*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
    for (const auto& t : kTasks)
        if (up == t.key) return t.text;
    for (char& c : up)
        if (c == '_') c = ' ';
    return up;
}

/// <summary>A pilot of the roster (a row with a callsign).</summary>
struct Pilot {
    std::string callsign;
    int seat = -1;  // a seat byte, -1: none
    bool host = false, ready = false, briefing = false, you = false;
    bool lacks = false;  // the host's warning: this pilot's PC cannot fly the mission (set for clients only)
};

/// <summary>The pilots of a roster, in its order; free-seat rows (no callsign) are not pilots. lacking: the callsigns the
/// host warns about.</summary>
inline std::vector<Pilot> pilots_of(const net::LobbyRow* rows, size_t n, const std::vector<std::string>& lacking) {
    std::vector<Pilot> out;
    for (size_t i = 0; i < n; ++i) {
        const net::LobbyRow& r = rows[i];
        if (!r.callsign[0]) continue;
        Pilot p;
        p.callsign = r.callsign;
        p.seat = r.seat == net::kNoSeat ? -1 : r.seat;
        p.host = (r.flags & net::kLobbyRowHost) != 0;
        p.ready = (r.flags & net::kLobbyRowReady) != 0;
        p.briefing = (r.flags & net::kLobbyRowBriefing) != 0;
        p.you = (r.flags & net::kLobbyRowYou) != 0;
        p.lacks = !p.host && std::find(lacking.begin(), lacking.end(), p.callsign) != lacking.end();
        out.push_back(p);
    }
    return out;
}

/// <summary>The status word of a pilot. full: the Pilots tab's wording, where the host in the briefing reads "Host, in
/// briefing" (the seats pane has less room and keeps "In briefing").</summary>
inline std::wstring pilot_status(const Pilot& p, bool full) {
    if (p.lacks) return L"Can't fly";
    if (p.seat < 0) return L"No seat";
    if (p.briefing && (p.host || !p.ready)) return full && p.host ? L"Host, in briefing" : L"In briefing";
    if (p.host) return L"Host";
    return p.ready ? L"Ready" : L"Not ready";
}

/// <summary>One flight of the list: the roster's seats and the file's facts.</summary>
struct FlightView {
    int index = 0;  // the flight's index in the mission (seat byte / 4)
    std::string callsign, aircraft, task, base, loadout;
    int start = 0;
    int members = 0;  // the flight's size
    int seats = 0;    // its seats (the first four members)
    uint8_t dead = 0; // bit m: seat m is lost
    int holder[net::kSeatMembers] = {-1, -1, -1, -1};  // the pilot (index in Model::pilots) in each seat
    int taken = 0;      // seats with a pilot
    int available = 0;  // seats that exist and live, or hold a pilot
    int open = 0;       // seats a pilot can take now
};

struct Model {
    std::vector<Pilot> pilots;
    std::vector<FlightView> flights;  // in list order: by home base (in the order the bases first appear), then flight order
    bool named = false;               // the file's facts were found for the roster's flights
};

inline int popcount8(unsigned v) {
    int n = 0;
    for (; v; v >>= 1) n += v & 1;
    return n;
}

/// <summary>
/// The list model. Flights come from the roster (which has their seats), named from the mission file when the same
/// mission is held here (facts empty: "FLIGHT n" with nothing else). Bases are grouped in the order their first flight
/// appears; within a base the flights keep the mission's order.
/// </summary>
inline Model build_model(const net::LobbyFlight* flights, size_t n, const std::vector<net::SeatFlight>& facts,
                         std::vector<Pilot> pilots) {
    Model m;
    m.pilots = std::move(pilots);
    m.named = !facts.empty();
    std::vector<FlightView> all;
    for (size_t i = 0; i < n; ++i) {
        FlightView f;
        f.index = flights[i].index;
        f.seats = 0;
        for (int s = 0; s < (std::min<int>)(flights[i].seats, net::kSeatMembers); ++s)
            if (net::seat_of(f.index, s) >= 0) f.seats = s + 1;  // flight 63 has no fourth seat: byte 255 is none
        f.dead = flights[i].dead;
        f.members = f.seats;
        char name[24];
        std::snprintf(name, sizeof(name), "FLIGHT %d", f.index + 1);
        f.callsign = name;
        for (const net::SeatFlight& s : facts) {
            if (s.index != f.index) continue;
            if (s.callsign[0]) f.callsign = s.callsign;
            f.aircraft = s.aircraft;
            f.task = task_text(s.task);
            f.base = s.base;
            f.loadout = s.loadout;
            f.start = s.start;
            f.members = (std::max)(s.members, f.seats);
            break;
        }
        for (size_t p = 0; p < m.pilots.size(); ++p) {
            net::Seat st;
            if (m.pilots[p].seat < 0 || !net::seat_from_byte(static_cast<uint8_t>(m.pilots[p].seat), &st)) continue;
            if (st.flight == f.index && st.member < f.seats) f.holder[st.member] = static_cast<int>(p);
        }
        for (int s = 0; s < f.seats; ++s) {
            const bool held = f.holder[s] >= 0, lost = (f.dead >> s) & 1;
            f.taken += held;
            f.available += held || !lost;
            f.open += !held && !lost;
        }
        all.push_back(f);
    }
    std::vector<std::string> bases;
    for (const FlightView& f : all)
        if (std::find(bases.begin(), bases.end(), f.base) == bases.end()) bases.push_back(f.base);
    for (const std::string& b : bases)
        for (const FlightView& f : all)
            if (f.base == b) m.flights.push_back(f);
    return m;
}

/// <summary>One row of the TEXTLIST: five cells, and what a click on it means.</summary>
struct ListRow {
    std::wstring cell[kColumns];
    int flight = -1;  // Flights tab: the flight's index in Model::flights (-1: a heading, which cannot be clicked)
    int pilot = -1;   // Pilots tab: the pilot's index in Model::pilots
    bool selectable() const { return flight >= 0 || pilot >= 0; }
    bool operator==(const ListRow& o) const {
        return flight == o.flight && pilot == o.pilot && std::equal(std::begin(cell), std::end(cell), std::begin(o.cell));
    }
};

/// <summary>The column headings of a tab.</summary>
inline const wchar_t* const* column_heads(Tab t) {
    static const wchar_t* const kFlights[kColumns] = {L"Flight", L"Aircraft", L"Task", L"Seats", L"Pilots"};
    static const wchar_t* const kPilots[kColumns] = {L"Pilot", L"Seat", L"Aircraft", L"Base", L"Status"};
    return t == Tab::Flights ? kFlights : kPilots;
}

inline std::wstring upper(std::wstring s) {
    for (wchar_t& c : s)
        if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - 32);
    return s;
}

/// <summary>Who is in a flight, for the Flights tab's last column (13 characters at most): the names, else the first one
/// and how many more.</summary>
inline std::wstring who_text(const Model& m, const FlightView& f) {
    std::vector<std::string> names;
    for (int s = 0; s < f.seats; ++s)
        if (f.holder[s] >= 0) names.push_back(m.pilots[static_cast<size_t>(f.holder[s])].callsign);
    std::string joined;
    for (const std::string& n : names) joined += (joined.empty() ? "" : ", ") + n;
    if (joined.size() <= 18) return wide(joined);
    return fit(wide(names[0]), 12) + L" +" + std::to_wstring(names.size() - 1);
}

/// <summary>The Flights tab: a heading row for each home base, then its flights. Heading text stands out only through its
/// dashes (a list row has no colour of its own).</summary>
inline std::vector<ListRow> flight_rows(const Model& m) {
    std::vector<ListRow> rows;
    const std::string* base = nullptr;
    for (size_t i = 0; i < m.flights.size(); ++i) {
        const FlightView& f = m.flights[i];
        if (!base || *base != f.base) {
            base = &f.base;
            ListRow h;
            h.cell[0] = L"-- " + (f.base.empty() ? std::wstring(L"NO BASE") : upper(fit(wide(f.base), 36))) + L" --";
            rows.push_back(h);
        }
        ListRow r;
        r.flight = static_cast<int>(i);
        r.cell[0] = fit(wide(f.callsign), 17);
        r.cell[1] = fit(wide(f.aircraft), 11);
        r.cell[2] = fit(wide(f.task), 12);
        r.cell[3] = std::to_wstring(f.taken) + L"/" + std::to_wstring(f.available);
        r.cell[4] = who_text(m, f);
        rows.push_back(r);
    }
    return rows;
}

/// <summary>The flight of a pilot's seat (index in Model::flights), -1 for a pilot with none.</summary>
inline int flight_of_pilot(const Model& m, int pilot) {
    net::Seat st;
    if (pilot < 0 || static_cast<size_t>(pilot) >= m.pilots.size() || m.pilots[static_cast<size_t>(pilot)].seat < 0 ||
        !net::seat_from_byte(static_cast<uint8_t>(m.pilots[static_cast<size_t>(pilot)].seat), &st))
        return -1;
    for (size_t i = 0; i < m.flights.size(); ++i)
        if (m.flights[i].index == st.flight) return static_cast<int>(i);
    return -1;
}

/// <summary>"CALLSIGN 1-n" for a seat byte of the model's flights, "#n" when its flight is not listed, "-" for none.</summary>
inline std::wstring seat_text(const Model& m, int seat) {
    net::Seat st;
    if (seat < 0 || !net::seat_from_byte(net::seat_wire(seat), &st)) return L"-";
    for (const FlightView& f : m.flights)
        if (f.index == st.flight) return wide(f.callsign) + L" 1-" + std::to_wstring(st.member + 1);
    return L"#" + std::to_wstring(seat + 1);
}

/// <summary>The Pilots tab: one row per pilot, in roster order (no free seats): seat, aircraft, base and status.</summary>
inline std::vector<ListRow> pilot_rows(const Model& m) {
    std::vector<ListRow> rows;
    for (size_t i = 0; i < m.pilots.size(); ++i) {
        const Pilot& p = m.pilots[i];
        ListRow r;
        r.pilot = static_cast<int>(i);
        r.cell[0] = fit(wide(p.callsign), p.you ? 11 : 17) + (p.you ? L" (you)" : L"");
        const int fl = flight_of_pilot(m, static_cast<int>(i));
        r.cell[1] = fit(seat_text(m, p.seat), 11);
        if (fl >= 0) {
            r.cell[2] = fit(wide(m.flights[static_cast<size_t>(fl)].aircraft), 11);
            r.cell[3] = fit(wide(m.flights[static_cast<size_t>(fl)].base), 11);
        }
        r.cell[4] = pilot_status(p, true);
        rows.push_back(r);
    }
    return rows;
}

/// <summary>What a click on a list row selects: the flight (index in Model::flights) it stands for or its pilot's flight,
/// -1 for a heading, a pilot with no seat or a row out of range.</summary>
inline int flight_of_row(const Model& m, const std::vector<ListRow>& rows, int row) {
    if (row < 0 || static_cast<size_t>(row) >= rows.size()) return -1;
    const ListRow& r = rows[static_cast<size_t>(row)];
    return r.flight >= 0 ? r.flight : flight_of_pilot(m, r.pilot);
}

/// <summary>The row of the Flights tab that shows flight `flight` (index in Model::flights), -1 if none.</summary>
inline int row_of_flight(const std::vector<ListRow>& rows, int flight) {
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].flight == flight && flight >= 0) return static_cast<int>(i);
    return -1;
}

enum class SeatKind { None, Own, Other, Free, Lost };

/// <summary>One of the seats pane's four rows.</summary>
struct SeatRow {
    SeatKind kind = SeatKind::None;
    int seat = -1;  // the seat byte, -1 for a row with no seat
    std::wstring label, status;
};

inline std::vector<SeatRow> seat_rows(const Model& m, const FlightView& f) {
    std::vector<SeatRow> rows(kSeatRows);
    for (int s = 0; s < f.seats && s < kSeatRows; ++s) {
        SeatRow& r = rows[static_cast<size_t>(s)];
        r.seat = net::seat_of(f.index, s);
        const std::wstring head = wide(f.callsign) + L" 1-" + std::to_wstring(s + 1) + L"   ";
        if (f.holder[s] >= 0) {
            const Pilot& p = m.pilots[static_cast<size_t>(f.holder[s])];
            r.kind = p.you ? SeatKind::Own : SeatKind::Other;
            r.label = fit(head + wide(p.callsign) + (p.you ? L" (you)" : L""), kLabelChars);
            r.status = pilot_status(p, false);
        } else if ((f.dead >> s) & 1) {
            r.kind = SeatKind::Lost;
            r.label = fit(head + L"lost", kLabelChars);
            r.status = L"Closed";
        } else {
            r.kind = SeatKind::Free;
            r.label = fit(head + L"free (AI)", kLabelChars);
            r.status = L"Open";
        }
    }
    return rows;
}

/// <summary>The seats pane's text lines for a flight (title, base and start, note on the flight's other members, loadout).</summary>
struct PaneText {
    std::wstring title, info, note, loadout;
};

inline PaneText pane_text(const FlightView& f) {
    PaneText t;
    std::wstring title = wide(f.callsign);
    if (!f.aircraft.empty()) title += L"  " + wide(f.aircraft);
    if (!f.task.empty()) title += L"  " + wide(f.task);
    t.title = fit(title, kTitleChars);
    std::wstring info = f.base.empty() ? L"" : wide(f.base);
    if (f.start >= 60) info += (info.empty() ? L"" : L", ") + std::wstring(L"starts in ") + std::to_wstring(f.start / 60) + L" min";
    t.info = fit(info, kPaneChars);
    if (f.members > f.seats) {
        t.note = L"+" + std::to_wstring(f.members - f.seats) + L" AI: the rest fly with the AI";
    } else {
        t.note = L"Click a free seat to take it.";
    }
    t.loadout = f.loadout.empty() ? L"" : fit(L"Loadout: " + wide(f.loadout), kPaneChars);
    return t;
}

/// <summary>The flight to show on opening, or when the picked one is gone: the one holding this pilot's seat, else the
/// first. Index in Model::flights, -1 when there are none.</summary>
inline int default_flight(const Model& m) {
    for (size_t i = 0; i < m.pilots.size(); ++i)
        if (m.pilots[i].you) {
            const int f = flight_of_pilot(m, static_cast<int>(i));
            if (f >= 0) return f;
        }
    return m.flights.empty() ? -1 : 0;
}

/// <summary>The flight with this mission index (-1 if none).</summary>
inline int find_flight(const Model& m, int index) {
    for (size_t i = 0; i < m.flights.size(); ++i)
        if (m.flights[i].index == index) return static_cast<int>(i);
    return -1;
}

}  // namespace LazyWorks::SF2Patch::hooks::picker
