// The briefing seat. The stock Hangar, Loadout and Planning Map screens work on the mission's player flight (+0x2b24, member
// +0x2b28); in a lobby session they should show the flight the pilot picked in the lobby. So when one of those screens is
// about to open, the mission's player fields are pointed at the pilot's seat, and put back as soon as another screen opens
// and before the flight starts or the mission is saved: a start and a Save must see the mission's own player flight on every
// PC (the seat is then taken by world_sync's move_seat). Menu thread only: the flight list's getter and every screen move
// the shared list cursor. See lazy-sf2-recon: recon-notes §31, §36.4-36.5 and §37.2.
//
// The Loadout screen's Fly button starts the flight at once; in a lobby session it is turned into Back here.
#include <windows.h>

#include <cstring>
#include <vector>

#include "hooks/briefing_seat_logic.h"
#include "hooks/hook_util.h"
#include "hooks/hooks.h"
#include "log.h"
#include "net/world_proto.h"

namespace LazyWorks::SF2Patch::hooks {
namespace {

constexpr DWORD kSmStamp = 0x51d220e5, kSmSize = 0xc1000;
constexpr DWORD kRvaLoadoutEvent = 0x567b0;  // LoadoutScreenClass slot 3: HandleEvent(event*)
constexpr BYTE kEventPrologue[] = {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x56, 0x50, 0x8b, 0xf1};
// The mission object (SingleMission's own view, not the +0xc0 one the screens use).
constexpr size_t kOffType = 0x2b20, kOffFlight = 0x2b24, kOffMember = 0x2b28, kOffSide = 0x30, kOffNation = 0x2904;
constexpr size_t kOffFlightHead = 0x2c10, kOffFlightCount = 0x2c18, kNodeNext = 0x00, kNodeRec = 0x08;
// The flight record: nation (short), side mask, time offset (float), member count, waypoints, member records.
constexpr size_t kFlightNation = 0x80, kFlightSide = 0x88, kFlightOffset = 0x90, kFlightMembers = 0xe8;
constexpr size_t kFlightWaypoints = 0xf4, kFlightWaypointArr = 0xf8, kWaypointBytes = 0x30, kWaypointTime = 0x24;
constexpr size_t kFlightMemberArr = 0x938, kMemberBytes = 0x2d0, kMemberType = 0x128;
constexpr int kMaxFlights = 4096, kMaxWaypoints = 512;

struct Flights {
    std::vector<BYTE*> rec;
};

// Menu thread only.
SeatState g_state;
int g_seat = -1;  // the seat the applied state points at

/// <summary>The mission's flight records in list order. SEH only.</summary>
bool read_flights(const BYTE* msn, Flights* out) {
    out->rec.clear();
    __try {
        int count = 0;
        std::memcpy(&count, msn + kOffFlightCount, sizeof(count));
        if (count < 0 || count > kMaxFlights) return false;
        const BYTE* node = *reinterpret_cast<const BYTE* const*>(msn + kOffFlightHead);
        for (int i = 0; i < count; ++i, node = *reinterpret_cast<const BYTE* const*>(node + kNodeNext)) {
            if (!node) return false;
            BYTE* rec = *reinterpret_cast<BYTE* const*>(node + kNodeRec);
            if (!rec) return false;
            out->rec.push_back(rec);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>The flight's objective waypoint time (see objective_time). SEH only.</summary>
bool read_objective(const BYTE* rec, float* out) {
    __try {
        int16_t n = 0;
        std::memcpy(&n, rec + kFlightWaypoints, sizeof(n));
        if (n < 0 || n > kMaxWaypoints) return false;
        uint8_t flags[kMaxWaypoints];
        float times[kMaxWaypoints];
        for (int i = 0; i < n; ++i) {
            const BYTE* w = rec + kFlightWaypointArr + static_cast<size_t>(i) * kWaypointBytes;
            flags[i] = w[0];
            std::memcpy(&times[i], w + kWaypointTime, sizeof(float));
        }
        *out = objective_time(flags, times, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>The five mission fields and every flight's +0x90, as they are now. SEH only.</summary>
bool read_live(const BYTE* msn, const Flights& fl, SeatCanon* out) {
    __try {
        std::memcpy(&out->flight, msn + kOffFlight, 4);
        std::memcpy(&out->member, msn + kOffMember, 4);
        std::memcpy(&out->type, msn + kOffType, 4);
        std::memcpy(&out->side, msn + kOffSide, 4);
        std::memcpy(&out->nation, msn + kOffNation, 4);
        out->offsets.assign(fl.rec.size(), 0.0f);
        for (size_t i = 0; i < fl.rec.size(); ++i) std::memcpy(&out->offsets[i], fl.rec[i] + kFlightOffset, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>Writes the five fields, and the offsets of the flights there are values for. SEH only.</summary>
bool write_fields(BYTE* msn, const Flights& fl, const SeatCanon& c) {
    __try {
        std::memcpy(msn + kOffFlight, &c.flight, 4);
        std::memcpy(msn + kOffMember, &c.member, 4);
        std::memcpy(msn + kOffType, &c.type, 4);
        std::memcpy(msn + kOffSide, &c.side, 4);
        std::memcpy(msn + kOffNation, &c.nation, 4);
        for (size_t i = 0; i < fl.rec.size() && i < c.offsets.size(); ++i) std::memcpy(fl.rec[i] + kFlightOffset, &c.offsets[i], 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>The seat flight's member's fields (not the offsets). false when it has no such member. SEH only.</summary>
bool read_seat_head(const BYTE* rec, int flight, int member, SeatCanon* out) {
    __try {
        int16_t members = 0, nation = 0;
        std::memcpy(&members, rec + kFlightMembers, sizeof(members));
        if (member >= members) return false;
        std::memcpy(&nation, rec + kFlightNation, sizeof(nation));
        out->flight = flight;
        out->member = member;
        out->nation = nation;
        std::memcpy(&out->side, rec + kFlightSide, 4);
        std::memcpy(&out->type, rec + kFlightMemberArr + static_cast<size_t>(member) * kMemberBytes + kMemberType, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>What the mission's fields are with `seat` the player's. false when the seat is not in the mission.</summary>
bool seat_fields(const Flights& fl, int seat, SeatCanon* out) {
    const int flight = seat / net::kSeatMembers, member = seat % net::kSeatMembers;
    if (seat < 0 || flight >= static_cast<int>(fl.rec.size()) || !read_seat_head(fl.rec[static_cast<size_t>(flight)], flight, member, out))
        return false;
    std::vector<float> objective;
    for (BYTE* rec : fl.rec) {
        float t = 0.0f;
        if (!read_objective(rec, &t)) return false;
        objective.push_back(t);
    }
    out->offsets = time_offsets(objective, flight);
    return true;
}

bool in_lobby_session() {
    const NetRole role = net_session_role();
    return role == NetRole::Host ? host_lobby_on() : role == NetRole::Client && world_lobby_hash() != 0;
}

bool is_briefing_screen(const wchar_t* name) {
    for (const wchar_t* s : {L"HangarScreen", L"LoadoutScreen", L"PlanningMapScreen", L"BriefingScreen"})
        if (_wcsicmp(name, s) == 0) return true;
    return false;
}

void apply(const wchar_t* screen) {
    BYTE* msn = static_cast<BYTE*>(sm_msn_object());
    const int seat = world_own_seat();
    if (!msn || seat < 0 || seat >= net::kNoSeat) return;
    if (g_state.applied && g_state.msn != msn) g_state.forget();  // the mission DLL was loaded again
    Flights fl;
    SeatCanon live, want;
    if (!read_flights(msn, &fl) || !read_live(msn, fl, &live)) {
        LOG("briefing seat: the mission could not be read; the briefing shows the mission's own player flight");
        return;
    }
    if (g_state.applied && g_seat == seat) return;  // the screens read the same fields as at the last entry
    if (!g_state.applied) g_state.take_canon(msn, live);
    if (!seat_fields(fl, seat, &want)) {
        LOG("briefing seat: seat %d is not a flight and member of this mission; the briefing shows the mission's own player flight", seat);
        briefing_seat_restore("the seat is not in the mission");
        return;
    }
    if (want.flight == g_state.canon.flight && want.member == g_state.canon.member) {
        briefing_seat_restore("the seat is the mission's own");
        return;
    }
    const bool first = !g_state.applied;
    if (!write_fields(msn, fl, want)) {
        LOG("briefing seat: ERR writing the mission faulted");
        briefing_seat_restore("the write faulted");
        return;
    }
    g_state.applied = true;
    g_seat = seat;
    LOG("briefing seat: %ls shows flight %d member %d (aircraft type %d) as the player flight%s; the mission's own is flight %d member %d",
        screen, want.flight, want.member, want.type, first ? "" : " (the seat changed)", g_state.canon.flight, g_state.canon.member);
}

using Event_t = void(__fastcall*)(void* self, void* edx, const int* ev);
Event_t o_event = nullptr;
HMODULE g_base = nullptr;

void __fastcall h_event(void* self, void* edx, const int* ev) {
    lobby_loadout_event_enter(self);
    o_event(self, edx, ev);
    lobby_loadout_event_leave();
}

}  // namespace

void briefing_seat_screen(const wchar_t* name) {
    if (!name || !in_lobby_session()) return;
    if (!is_briefing_screen(name)) {
        if (g_state.applied) LOG("briefing seat: %ls opens", name);
        briefing_seat_restore("a screen that is not a briefing screen opens");
        return;
    }
    lobby_briefing_opened();
    apply(name);
}

void briefing_seat_restore(const char* why) {
    if (!g_state.applied) return;
    BYTE* msn = static_cast<BYTE*>(sm_msn_object());
    Flights fl;
    const bool same = msn && msn == g_state.msn && read_flights(msn, &fl);
    const bool offsets = same && fl.rec.size() == g_state.canon.offsets.size();
    if (same) {
        SeatCanon c = g_state.canon;
        if (!offsets) c.offsets.clear();  // the flight list changed: the offsets are not ours to put back
        if (write_fields(msn, fl, c))
            LOG("briefing seat: the mission's own player flight %d member %d is back (%s)%s", c.flight, c.member, why,
                offsets ? "" : "; ERR the flight list changed, the time offsets were left");
        else
            LOG("briefing seat: ERR putting the mission's own player flight back faulted (%s)", why);
    } else {
        LOG("briefing seat: the mission object changed since the seat was applied (%s); nothing to put back", why);
    }
    g_state.forget();
    g_seat = -1;
}

void briefing_seat_forget() {
    if (g_state.applied) LOG("briefing seat: the mission is loaded again; what was applied is gone with it");
    g_state.forget();
    g_seat = -1;
}

void briefing_seat_on_modules_loaded() {
    HMODULE m = GetModuleHandleW(L"SingleMission.dll");
    if (!m || lobby_menu_code_path().empty()) return;  // only where the lobby can exist at all
    const auto* target = static_cast<const BYTE*>(at_rva(m, kRvaLoadoutEvent));
    if (m == g_base && *target == 0xE9) return;  // hooked (MinHook writes a JMP rel32)
    static HMODULE bad = nullptr;
    if (m == bad) return;
    if (!is_expected_build(m, kSmStamp, kSmSize, "SingleMission.dll") ||
        std::memcmp(target, kEventPrologue, sizeof(kEventPrologue)) != 0) {
        bad = m;
        LOG("briefing seat: the Loadout screen's event handler is not hooked (build or prologue); its Fly button starts the flight");
        return;
    }
    (void)MH_RemoveHook(at_rva(m, kRvaLoadoutEvent));  // an entry left by an earlier image at this base
    if (create_and_enable(at_rva(m, kRvaLoadoutEvent), reinterpret_cast<void*>(&h_event), reinterpret_cast<void**>(&o_event),
                          "SingleMission Loadout screen events"))
        g_base = m;
}

}  // namespace LazyWorks::SF2Patch::hooks
