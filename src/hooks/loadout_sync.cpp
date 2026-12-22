// Hand-edited aircraft loadouts in a lobby session (v18). The stock Loadout screen writes the stores of one aircraft into
// its record in the mission's flight list, and a Save writes only the loadout's name, so a mission shared by Save and Load
// loses every hand edit. This sends the edits instead: by weapon and rack name (the ids are local to each install), to
// the host, which hands them to every pilot. See lazy-sf2-recon: recon-notes §36.4 and §37.3.
//
// Everything here runs on the menu thread (the Loadout screen's exit, the lobby's tick, a mission load): the network
// threads only fill the tables read through host_loadouts and world_loadouts.
#include <windows.h>

#include <cstring>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "hooks/loadout_stores_logic.h"
#include "log.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr DWORD kSmStamp = 0x51d220e5, kSmSize = 0xc1000;
constexpr DWORD kRvaMsn = 0xa67c0, kRvaMsnVtable = 0x8b924;
constexpr DWORD kRvaLoadoutExit = 0x56730;  // LoadoutScreenClass slot 6 (thiscall, no arguments)
constexpr DWORD kRvaRegistry = 0xb5ce0;     // global: the weapon registry service object
// Its vtable slots (WeaponDataManagerClass in MissileObject.dll): +0x4 id -> the record's full (display) name, +0x8 id ->
// the record (null past the table), +0xc type name -> id (case-insensitive, first match, -1 if none). The record starts
// with its type name, wchar[64]. See lazy-sf2-recon: recon-notes �37.3.
constexpr size_t kRegIdToRecord = 2, kRegNameToId = 3;
constexpr size_t kTypeNameChars = 64;
constexpr BYTE kExitPrologue[] = {0x56, 0x8b, 0xf1, 0x8b, 0x06, 0x8b, 0x50, 0x34, 0xff};
// The mission: its flight list (node +0x00 next, +0x08 record), count, and the flight record's member count and member
// records (each with its station table).
constexpr size_t kOffFlightHead = 0x2c10, kOffFlightCount = 0x2c18, kNodeNext = 0x00, kNodeRec = 0x08;
constexpr size_t kFlightMembers = 0xe8, kFlightMemberArr = 0x938, kMemberBytes = 0x2d0;
constexpr size_t kMemberLoadoutIndex = 0x146, kMemberStations = 0x148, kStationBytes = 0xc;
constexpr int kMaxFlights = 4096;

struct FlightRef {
    BYTE* rec = nullptr;
    int members = 0;
    uint32_t key = 0;  // hash of the flight's callsign and size: tells a flight list that changed under an index
};

// Menu thread only.
uint32_t g_loaded_id = 0;           // the shared mission this PC's aircraft were last loaded from (0: none)
bool g_have_base = false;
std::vector<uint32_t> g_flight_keys;  // the flights' keys when the baseline was taken
std::map<unsigned, Stores> g_base;  // (flight << 8 | member): the stores as last sent, received or loaded
uint32_t g_applied_seq = 0;         // the newest table number applied (or this PC's own)
std::map<unsigned, net::AircraftLoadout> g_mine;  // client: what this PC sent for g_loaded_id, until the table shows it

unsigned key_of(int flight, int member) { return static_cast<unsigned>(flight) << 8 | static_cast<unsigned>(member); }

/// <summary>Logs the first time for each text (an unknown weapon is met on every edit of it).</summary>
void log_once(const std::string& text) {
    static std::set<std::string> seen;
    if (seen.size() < 256 && seen.insert(text).second) LOG("loadout: %s", text.c_str());
}

BYTE* msn_object() {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    if (!sm) return nullptr;
    static HMODULE checked = nullptr;
    static bool ok = false;
    if (sm != checked) {
        checked = sm;
        ok = is_expected_build(sm, kSmStamp, kSmSize, "SingleMission.dll");
    }
    if (!ok) return nullptr;
    BYTE* msn = static_cast<BYTE*>(at_rva(sm, kRvaMsn));
    __try {
        if (*reinterpret_cast<void**>(msn) != at_rva(sm, kRvaMsnVtable)) return nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
    return msn;
}

/// <summary>The mission's flights in list order. SEH only.</summary>
bool read_flights(const BYTE* msn, std::vector<FlightRef>* out) {
    out->clear();
    __try {
        int count = 0;
        std::memcpy(&count, msn + kOffFlightCount, sizeof(count));
        if (count < 0 || count > kMaxFlights) return false;
        const BYTE* node = *reinterpret_cast<const BYTE* const*>(msn + kOffFlightHead);
        for (int i = 0; i < count && node; ++i, node = *reinterpret_cast<const BYTE* const*>(node + kNodeNext)) {
            FlightRef f;
            f.rec = *reinterpret_cast<BYTE* const*>(node + kNodeRec);
            int16_t members = 0;
            if (f.rec) std::memcpy(&members, f.rec + kFlightMembers, sizeof(members));
            f.members = members < 0 ? 0 : members > net::kLoadoutMembers ? net::kLoadoutMembers : members;
            uint32_t h = 2166136261u;  // FNV-1a over the callsign (wide characters, at most 16) and the size
            for (int c = 0; f.rec && c < 16; ++c) {
                wchar_t ch = 0;
                std::memcpy(&ch, f.rec + 2 * c, sizeof(ch));
                if (!ch) break;
                h = (h ^ static_cast<uint32_t>(ch)) * 16777619u;
            }
            f.key = (h ^ static_cast<uint32_t>(f.members)) * 16777619u;
            out->push_back(f);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_stores(const FlightRef& f, int member, Stores* out) {
    __try {
        const BYTE* m = f.rec + kFlightMemberArr + static_cast<size_t>(member) * kMemberBytes + kMemberStations;
        for (int i = 0; i < net::kLoadoutStations; ++i) {
            Station st;
            std::memcpy(&st.weapon, m + i * kStationBytes, sizeof(int32_t));
            std::memcpy(&st.rack, m + i * kStationBytes + 4, sizeof(int32_t));
            std::memcpy(&st.quantity, m + i * kStationBytes + 8, sizeof(int16_t));
            out->s[i] = st.weapon == -1 ? Station{} : st;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>Writes all 32 stations, and sets the member's loadout index to -1 (a custom set: Save then writes None).</summary>
bool write_stores(const FlightRef& f, int member, const Stores& in) {
    __try {
        BYTE* rec = f.rec + kFlightMemberArr + static_cast<size_t>(member) * kMemberBytes;
        for (int i = 0; i < net::kLoadoutStations; ++i) {
            BYTE* m = rec + kMemberStations + i * kStationBytes;
            const int16_t pad = 0;
            std::memcpy(m, &in.s[i].weapon, sizeof(int32_t));
            std::memcpy(m + 4, &in.s[i].rack, sizeof(int32_t));
            std::memcpy(m + 8, &in.s[i].quantity, sizeof(int16_t));
            std::memcpy(m + 10, &pad, sizeof(pad));
        }
        const int16_t custom = -1;
        std::memcpy(rec + kMemberLoadoutIndex, &custom, sizeof(custom));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>The weapon registry service, or null. SEH only.</summary>
void* registry() {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    if (!sm) return nullptr;
    __try {
        void* reg = *static_cast<void**>(at_rva(sm, kRvaRegistry));
        return reg && *static_cast<void**>(reg) ? reg : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

/// <summary>The weapon registry as loadout_stores_logic.h wants it. The type name is the one the game's own lookup
/// takes (the display name is not).</summary>
struct Registry {
    void* reg;
    /// <summary>The ASCII type name of a weapon or rack id; false when it has no record or the name is not ASCII. SEH only.
    /// </summary>
    bool type_name(int id, std::string* out) const {
        using IdToRecord_t = const wchar_t* (__fastcall*)(void*, void*, int);
        __try {
            auto fn = reinterpret_cast<IdToRecord_t>((*static_cast<void***>(reg))[kRegIdToRecord]);
            const wchar_t* w = fn(reg, nullptr, id);
            if (!w) return false;
            out->clear();
            for (size_t i = 0; w[i]; ++i) {
                if (i >= kTypeNameChars || w[i] < 0x20 || w[i] > 0x7e) return false;
                out->push_back(static_cast<char>(w[i]));
            }
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    /// <summary>The id the registry gives a type name (-1: it has none on this PC). SEH only.</summary>
    int id_of(const std::string& name) const {
        using NameToId_t = int(__fastcall*)(void*, void*, const wchar_t*);
        wchar_t w[net::kLoadoutMaxName + 1] = {};
        for (size_t i = 0; i < name.size() && i < net::kLoadoutMaxName; ++i) w[i] = static_cast<unsigned char>(name[i]);
        __try {
            auto fn = reinterpret_cast<NameToId_t>((*static_cast<void***>(reg))[kRegNameToId]);
            return fn(reg, nullptr, w);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return -1;
        }
    }
};

/// <summary>The message for one aircraft's stores, in names. A station whose weapon or rack has no usable name is left out
/// (said once).</summary>
net::AircraftLoadout to_message(const Registry& reg, int flight, int member, const Stores& st) {
    net::AircraftLoadout m;
    m.flight = static_cast<uint8_t>(flight);
    m.member = static_cast<uint8_t>(member);
    for (int i = 0; i < net::kLoadoutStations; ++i) {
        if (st.s[i].weapon == -1) continue;
        net::LoadoutStation out;
        out.station = static_cast<uint8_t>(i);
        out.quantity = static_cast<uint8_t>(st.s[i].quantity < 0 ? 0 : st.s[i].quantity > net::kLoadoutMaxQuantity ? net::kLoadoutMaxQuantity : st.s[i].quantity);
        if (!loadout_name(reg, st.s[i].weapon, &out.weapon) || (st.s[i].rack != -1 && !loadout_name(reg, st.s[i].rack, &out.rack))) {
            log_once("a weapon or rack id (" + std::to_string(st.s[i].weapon) + ", " + std::to_string(st.s[i].rack) +
                     ") has no name that can be sent; that station is left out");
            continue;
        }
        m.stations.push_back(std::move(out));
    }
    return m;
}

/// <summary>This PC's stores for a message: names to ids. A station whose weapon or rack this PC does not know keeps what
/// it has (said once), so an edit from an install with other content cannot empty a station that was fine.</summary>
Stores from_message(const Registry& reg, const net::AircraftLoadout& m, const Stores& current) {
    std::vector<std::string> unknown;
    const Stores st = loadout_stores(reg, m, current, &unknown);
    for (const std::string& name : unknown) log_once("this PC does not know " + name + "; that station keeps what it has");
    return st;
}

/// <summary>Every aircraft's stores as they are now: what later edits are measured against.</summary>
void snapshot(const std::vector<FlightRef>& flights) {
    g_base.clear();
    g_flight_keys.clear();
    for (const FlightRef& f : flights) g_flight_keys.push_back(f.key);
    for (size_t f = 0; f < flights.size() && f <= static_cast<size_t>(net::kLoadoutMaxFlight); ++f)
        for (int m = 0; m < flights[f].members; ++m) {
            Stores st;
            if (read_stores(flights[f], m, &st)) g_base[key_of(static_cast<int>(f), m)] = st;
        }
    g_have_base = true;
}

/// <summary>Applies one edit to this PC's aircraft; the baseline follows what is read back. 0: not applied (no such
/// aircraft here, or the flight at that index is another one), 1: the stores were already these, 2: written.</summary>
int apply_one(const Registry& reg, const std::vector<FlightRef>& flights, const net::AircraftLoadout& e) {
    if (e.flight >= flights.size() || e.member >= flights[e.flight].members || e.flight_key != flights[e.flight].key) {
        log_once("no aircraft " + std::to_string(e.member) + " of the same flight " + std::to_string(e.flight) +
                 " on this PC; that edit is not applied");
        return 0;
    }
    const FlightRef& f = flights[e.flight];
    Stores now;
    const unsigned key = key_of(e.flight, e.member);
    const bool have_now = read_stores(f, e.member, &now);
    const Stores want = from_message(reg, e, now);  // read_stores failing leaves it empty: nothing to keep
    if (have_now && now == want) {
        g_base[key] = now;
        return 1;
    }
    const bool wrote = write_stores(f, e.member, want);
    Stores back;
    if (read_stores(f, e.member, &back)) g_base[key] = back;  // also after a fault part-way: it is not this pilot's edit
    return wrote ? 2 : 0;
}

bool own_edits_only(int* flight) {
    if (net_session_role() != NetRole::Client) return false;
    const int seat = world_own_seat();
    if (seat < 0) return false;
    *flight = seat / net::kSeatMembers;
    return true;
}

bool fetch_table(uint32_t after, std::vector<net::AircraftLoadout>* out, uint32_t* mission, uint32_t* seq) {
    return net_session_role() == NetRole::Host ? host_loadouts(after, out, mission, seq)
                                               : world_loadouts(after, out, mission, seq);
}

/// <summary>Applies the table's edits numbered after g_applied_seq. all: the ones this PC made too (after a load).</summary>
void apply_table(const Registry& reg, const std::vector<FlightRef>& flights, bool all) {
    std::vector<net::AircraftLoadout> edits;
    uint32_t mission = 0, seq = 0;
    if (g_loaded_id == 0) return;
    if (!all && g_applied_seq > 0) {  // a host that numbers from the start again (a new session): ask for everything
        uint32_t m2 = 0, s2 = 0;
        std::vector<net::AircraftLoadout> none;
        if (fetch_table(UINT32_MAX, &none, &m2, &s2) && s2 < g_applied_seq) g_applied_seq = 0;
    }
    if (!fetch_table(all ? 0 : g_applied_seq, &edits, &mission, &seq) || mission != g_loaded_id) {
        if (!all) return;  // the table is for another mission, or not here yet: nothing to take
        edits.clear();
        seq = 0;
    }
    const uint32_t own = net_session_role() == NetRole::Host ? 0 : world_client_tag();
    // Every edit in the host's order, this PC's own echo too: the host decides which change is the last.
    for (const net::AircraftLoadout& e : edits) {
        if (e.origin == own && own != 0) {  // the host has it (unless this PC edited the aircraft again since)
            const auto mine = g_mine.find(key_of(e.flight, e.member));
            if (mine != g_mine.end() && mine->second.same_stores(e)) g_mine.erase(mine);
        }
        if (apply_one(reg, flights, e) == 2)
            LOG("loadout: applied flight %u aircraft %u (%zu stations) from %s, number %u", static_cast<unsigned>(e.flight),
                static_cast<unsigned>(e.member), e.stations.size(), e.origin == own ? "this PC" : e.origin == 0 ? "the host" : "a pilot",
                static_cast<unsigned>(e.seq));
    }
    if (all) {
        // What this PC sent that the table does not show yet: still its own.
        for (const auto& kv : g_mine) {
            if (kv.second.mission_id != g_loaded_id) continue;
            bool newer = false;
            for (const net::AircraftLoadout& e : edits)
                if (e.flight == kv.second.flight && e.member == kv.second.member && e.origin != own) newer = true;
            if (!newer && apply_one(reg, flights, kv.second) == 2)
                LOG("loadout: applied flight %u aircraft %u again (this PC's edit, not in the host's table yet)",
                    static_cast<unsigned>(kv.second.flight), static_cast<unsigned>(kv.second.member));
        }
    }
    if (seq > g_applied_seq) g_applied_seq = seq;
}

/// <summary>Sends the aircraft that differ from the baseline: the host's (all flights) or a pilot's (its own flight).
/// </summary>
void capture(const Registry& reg, const std::vector<FlightRef>& flights) {
    const NetRole role = net_session_role();
    int only_flight = -1;
    if (role == NetRole::Client && !own_edits_only(&only_flight)) return;
    for (size_t f = 0; f < flights.size() && f <= static_cast<size_t>(net::kLoadoutMaxFlight); ++f) {
        if (only_flight >= 0 && static_cast<int>(f) != only_flight) continue;
        if (f >= g_flight_keys.size() || g_flight_keys[f] != flights[f].key) {
            log_once("flight " + std::to_string(f) + " is not the flight the stores were loaded for (the mission was edited); its aircraft are not shared");
            continue;
        }
        for (int m = 0; m < flights[f].members; ++m) {
            Stores now;
            if (!read_stores(flights[f], m, &now)) continue;
            const unsigned key = key_of(static_cast<int>(f), m);
            const auto base = g_base.find(key);
            if (base != g_base.end() && base->second == now) continue;
            g_base[key] = now;
            if (base == g_base.end()) continue;  // not in the mission as loaded: nothing to measure against
            net::AircraftLoadout msg = to_message(reg, static_cast<int>(f), m, now);
            msg.mission_id = g_loaded_id;
            msg.flight_key = flights[f].key;
            uint8_t probe[net::kAircraftLoadoutMax];
            if (net::encode(msg, probe, sizeof(probe)) == 0) {
                log_once("flight " + std::to_string(f) + " aircraft " + std::to_string(m) + " has stores that do not fit one message; not shared");
                continue;
            }
            if (role == NetRole::Host) {
                net::LoadoutResult r{};
                if (host_loadout_local(msg, &r))
                    LOG("loadout: flight %zu aircraft %d changed here (%zu stations): %s", f, m, msg.stations.size(),
                        r == net::LoadoutResult::Stored ? "sent to the pilots" : r == net::LoadoutResult::Unchanged ? "the pilots have it"
                                                                                : "the host's table refused it (the mission changed)");
            } else if (world_loadout_send(msg)) {
                g_mine[key] = msg;
                LOG("loadout: flight %zu aircraft %d changed here (%zu stations): sent to the host", f, m, msg.stations.size());
            }
        }
    }
}

using Exit_t = void(__fastcall*)(void* self, void* edx);
Exit_t o_exit = nullptr;
HMODULE g_exit_base = nullptr;

void __fastcall h_exit(void* self, void* edx) {
    o_exit(self, edx);
    loadout_moment("the Loadout screen closed");
}

}  // namespace

void* sm_msn_object() { return msn_object(); }

void loadout_on_modules_loaded() {
    HMODULE m = GetModuleHandleW(L"SingleMission.dll");
    if (!m || lobby_menu_code_path().empty()) return;  // only where the lobby can exist at all
    const auto* target = static_cast<const BYTE*>(at_rva(m, kRvaLoadoutExit));
    if (m == g_exit_base && *target == 0xE9) return;  // hooked (MinHook writes a JMP rel32)
    static HMODULE bad = nullptr;
    if (m == bad) return;
    if (!is_expected_build(m, kSmStamp, kSmSize, "SingleMission.dll") ||
        std::memcmp(target, kExitPrologue, sizeof(kExitPrologue)) != 0) {
        bad = m;
        LOG("loadout: the Loadout screen's exit is not hooked (build or prologue); edits are sent at the lobby's other moments");
        return;
    }
    (void)MH_RemoveHook(at_rva(m, kRvaLoadoutExit));  // an entry left by an earlier image at this base
    if (create_and_enable(at_rva(m, kRvaLoadoutExit), reinterpret_cast<void*>(&h_exit), reinterpret_cast<void**>(&o_exit),
                          "SingleMission Loadout screen exit"))
        g_exit_base = m;
}

void loadout_loaded(uint32_t mission_id) {
    BYTE* msn = msn_object();
    std::vector<FlightRef> flights;
    g_loaded_id = mission_id;
    g_have_base = false;
    g_base.clear();
    g_applied_seq = 0;
    g_flight_keys.clear();
    for (auto it = g_mine.begin(); it != g_mine.end();) it = it->second.mission_id == mission_id ? std::next(it) : g_mine.erase(it);
    if (!msn || !read_flights(msn, &flights)) return;
    snapshot(flights);
    void* raw = registry();
    if (mission_id && raw && net_session_role() != NetRole::None) apply_table(Registry{raw}, flights, true);
}

void loadout_moment(const char* why, bool send) {
    if (net_session_role() == NetRole::None || !g_loaded_id || !g_have_base) return;
    BYTE* msn = msn_object();
    void* raw = registry();
    std::vector<FlightRef> flights;
    if (!msn || !raw || !read_flights(msn, &flights)) {
        log_once(std::string("the mission's flights or the weapon registry could not be read (") + why + "); nothing sent or applied");
        return;
    }
    if (net_session_role() == NetRole::Host) {  // the table is for the mission the aircraft were loaded for
        std::vector<net::AircraftLoadout> none;
        uint32_t mission = 0, seq = 0;
        if (!host_loadouts(UINT32_MAX, &none, &mission, &seq) || mission != g_loaded_id) return;
    }
    const Registry reg{raw};
    if (send) capture(reg, flights);
    apply_table(reg, flights, false);
}

bool loadout_flight_stations(int flight, std::vector<net::LoadoutStation>* out) {
    const auto it = g_base.find(key_of(flight, 0));
    void* raw = it == g_base.end() ? nullptr : registry();
    if (!raw) return false;
    *out = to_message(Registry{raw}, flight, 0, it->second).stations;
    return true;
}

void loadout_session_end() {
    briefing_seat_restore("the session ended");
    g_loaded_id = 0;
    g_have_base = false;
    g_base.clear();
    g_flight_keys.clear();
    g_mine.clear();
    g_applied_seq = 0;
}

}  // namespace LazyWorks::SF2Patch::hooks
