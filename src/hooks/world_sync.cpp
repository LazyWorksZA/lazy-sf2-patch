// Shared mission world, tasks T1/T2 (developer tool): saves the generated single mission to a .MSN file in the probe
// folder and runs from it (LAZYSF2_WORLD_SAVE=1), or runs a saved one instead of the generated mission
// (LAZYSF2_WORLD_LOAD=<file>), with the same RND seed and forced start options; after the mission's one creation pass
// it writes a manifest of every object, keyed by mission slot or placed record, for diffing two launches.
// Fixed RVAs, July 2013 build only. See lazy-sf2-recon: network-recon §10.1, §10.3 and §10.10.
#include <windows.h>

#include <intrin.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "hooks/aircraft_side.h"
#include "hooks/flight_msg.h"
#include "hooks/pilot_head_logic.h"
#include "hooks/building_logic.h"
#include "hooks/placed_keys.h"
#include "hooks/hook_util.h"
#include "hooks/gen_filter.h"
#include "hooks/mission_content.h"
#include "hooks/game_files.h"
#include "hooks/hooks.h"
#include "hooks/mp_hooks.h"
#include "hooks/jet_mirror.h"
#include "hooks/replay_math.h"
#include "hooks/spawn_draws_logic.h"
#include "hooks/world_files.h"
#include "hooks/world_logic.h"
#include "log.h"
#include "net/module_thread.h"
#include "text_codec.h"
#include "net/client_logic.h"
#include "net/mission_fetch.h"
#include "net/radar_follow.h"
#include "net/world_proto.h"
#include "net/world_stream_logic.h"

namespace LazyWorks::SF2Patch::hooks {

namespace {

constexpr DWORD kExeStamp = 0x51d22110, kExeSize = 0x62000;
constexpr DWORD kSmStamp = 0x51d220e5, kSmSize = 0xc1000;
constexpr DWORD kSmsStamp = 0x51d220ee, kSmsSize = 0x31000;
// MissionEditor.dll: the save routine its Accept, its Save button and its Cancel-and-save all call (recon-notes §32).
constexpr DWORD kMeStamp = 0x51d22109, kMeSize = 0x54000, kRvaEditorSave = 0xde00, kRvaEditorAcceptRet = 0x1782f;
constexpr DWORD kOmStamp = 0x51d21fa8, kOmSize = 0x28000;

// Exe: the service registry (recon-notes §18.1) and RND (network-recon §10.1.1).
constexpr DWORD kRvaSys = 0x414b4, kRvaSysVtable = 0x32330;
constexpr size_t kSlotGet = 0x08, kSlotRelease = 0x0c;
constexpr DWORD kRvaRnd = 0x3cf10, kRvaRndVtable = 0x31c6c, kRvaRndSeed = 0x7c50;
constexpr size_t kRndIndex = 0x4004, kRndSeedValue = 0x4008;

// SingleMission: the MSN object and its slots (Load 0, Save 1, Generate 4), the start call, the ini int getter and
// the Ground Object Density global.
constexpr DWORD kRvaMsn = 0xa67c0, kRvaMsnVtable = 0x8b924;
constexpr DWORD kRvaLoad = 0x4a980, kRvaSave = 0x45c60, kRvaGenerate = 0x9230;
constexpr DWORD kRvaStart = 0x31a20, kRvaIniGetInt = 0x14ae0, kRvaDensity = 0xb5d1c;
constexpr DWORD kRvaSlot32 = 0x85e0;  // MSN slot 32: writes the pilot into the player's seat, then runs the start
// The start's spawn decisions (recon-notes §30): Chance(pct) (cdecl, draws RND only for 1..99), the return addresses
// of its three calls in the start, and the list cursors they run under (node +0x08 is the record); the placed
// record's setup (thiscall(record, area + 0x98, ...), ret 0x14), which draws for each placed record.
constexpr DWORD kRvaChance = 0x16660, kRetFillerDensity = 0x321eb, kRetFlightChance = 0x32203, kRetGroundChance = 0x3248b;
constexpr size_t kOffFlightCursor = 0x2c0c, kOffGroundCursor = 0x2c20;
constexpr DWORD kRvaPlacedSetup = 0x3a2c0;
// The help flight's setup (thiscall(mission): type, skin and name picks) and the player flight's call setup that runs
// after the ground spawns; the help flight's object id once it is created.
constexpr DWORD kRvaHelpSetup = 0x312f0, kRvaPlayerCalls = 0x516f0;
constexpr size_t kOffHelpObj = 0x80f8;
// The flight list (node +0x00 next, +0x08 record) and the flight record's member count and slot index.
constexpr size_t kOffFlightHead = 0x2c10, kFlightNodeNext = 0x00, kFlightNodeRec = 0x08;
constexpr size_t kFlightMembers = 0xe8, kFlightSlot = 0x82;
// Mission object fields.
// The settings block: +0x04 type, +0x08 aircraft, +0x210 map, +0x418 time (h, m, s), +0x428 date (y, m, d).
constexpr size_t kOffHeader = 0x24d0;
constexpr size_t kHdrType = 0x04, kHdrAircraft = 0x08, kHdrMap = 0x210, kHdrTime = 0x418, kHdrDate = 0x428;
constexpr size_t kOffStartMode = 0x74, kOffPlayerObj = 0x1c, kOffPlayerFlight = 0x2b24, kOffPlayerMember = 0x2b28;
constexpr size_t kOffWeather = 0x2b48, kOffFlightCount = 0x2c18;
constexpr size_t kOffSlotCount = 0x2c88, kOffSlots = 0x2c8c, kOffFirstGroundSlot = 0x2c54, kSlotBytes = 0xe8;
constexpr size_t kSlotFormation = 0x00, kSlotMemberCount = 0x06, kSlotMembers = 0x24;
constexpr int kMaxMembers = 48, kMaxSlots = 4096;
// Target areas and placed records (recon-notes §26).
constexpr size_t kOffTargets = 0x2e30, kOffAreaCount = 0x690, kOffAreaArray = 0x694, kAreaBytes = 0x118;
constexpr size_t kAreaActive = 0x02, kAreaPos = 0x98, kAreaPlacedCount = 0xec, kAreaPlaced = 0xf8;
constexpr size_t kPlacedOffset = 0x2c, kPlacedIndex = 0x54, kPlacedModel = 0x5c, kPlacedId = 0x60, kPlacedObj = 0x64;
constexpr int kMaxAreas = 8192, kMaxPlaced = 4096;

// SingleMissionScreen: the New page's event handler; the settings block it passes to Generate.
constexpr DWORD kRvaNewEvent = 0x4300;
// The Load page's handler (thiscall(page, event), ret 4): on Accept/Fly it builds page +0x220 = the mission folder
// (page +0x18, from MMG slot 8) joined with the chosen name and ".MSN", and calls MSN slot 0 Load with it.
constexpr DWORD kRvaLoadEvent = 0x25e0;
constexpr size_t kLoadPagePath = 0x220;
constexpr size_t kPageSettings = 0x88;
constexpr int kEventAccept = 0x65, kEventFly = 0x67;

// ObjectManager group table (recon-notes §20); objects: flags, position, angles, type records.
constexpr DWORD kManagerRva = 0x234d0, kManagerVtableRva = 0x1d55c;
constexpr size_t kMgrGroupCount = 0x14, kMgrGroups = 0x18, kGroupStride = 0x54, kGrpCount = 0x30, kGrpSlots = 0x3c;
constexpr uint32_t kMaxGroups = 64, kMaxGroupSlots = 65536;
constexpr size_t kObjFlags = 0x0c, kObjPos = 0x38, kObjAngles = 0x100;
constexpr size_t kAircraftData = 0x380, kGroundTypeRec = 0x360, kTypeName = 0x04;

enum class Mode { Off, Save, Load };
// Set in world_install() from the variables, or by a lobby session (world_session_begin/end, menus only).
Mode g_mode = Mode::Off;
std::wstring g_session_dir;       // lobby session: where the world files go when the probe is off
char g_lobby_callsign[16] = {};   // a joined lobby session: this pilot's callsign for the roster
uint32_t g_lobby_hash = 0;        // ... and its content hash (0: no lobby)
std::wstring g_load_path;         // LAZYSF2_WORLD_LOAD, full path
bool g_join = false;              // a joined lobby session: fetch the host's mission in menus
bool g_seat_from_env = false;     // LAZYSF2_WORLD_SEAT was given: it wins over the host's seat
uint32_t g_tag = 0;               // join: this launch's world tag (the host keys our seat by it)
uint32_t g_fetched_id = 0;        // join: the mission id behind g_load_path
bool g_world_ended = false;       // join: the host's WorldEnd for this flight arrived; its stream is dropped
bool g_end_drop_logged = false, g_end_ignored_logged = false, g_hand_fail_logged = false;  // once per flight
bool g_hand_pending = false;       // a wanted hand-back failed: the game step tries again
std::string g_hand_reason;           // ... and why it was wanted
const wchar_t* g_hand_text = L"";
net::client_logic::HandBack g_hand_kind = net::client_logic::HandBack::None;  // why the world was handed back (or is wanted back)
double g_hand_next_try = 0;        // wall seconds: a failed hand-back is retried at most every 2 s
uint32_t g_flying_id = 0;         // join: the mission id of the flight under way (0: not the host's)
int g_host_seat = 0;              // join: the member the host flies
net::MissionFetch* g_fetch = nullptr;  // freed at a lobby session's end only (no join at DLL unload); set once, after start(), with a release store
std::atomic<bool> g_fetch_claimed{false};  // join: one caller makes and starts this session's fetch
std::atomic<DWORD> g_menu_tid{0};          // the thread that began the lobby session (the menu thread); 0: none, as with LAZYSF2_WORLD_JOIN
std::atomic<bool> g_world_host{false};  // a mission was published: this host streams its world to clients
uint32_t g_published_id = 0;  // the mission this host serves (game thread)
std::string g_published_theatre;  // its theatre (game thread)
int g_published_clock = -1;       // its start's time of day in seconds: g_armed is gone once the flight starts (game thread)
std::vector<net::SeatFlight> g_seat_flights;  // ... and its friendly flights, the lobby's seats (game thread)
std::vector<net::SeatFlight> g_fetched_flights;  // join: the friendly flights of the host's latest mission file (menu thread)
uint32_t g_fetched_flights_id = 0;               // ... and its mission id
bool g_remote = false;            // LAZYSF2_WORLD_REMOTE=1
int g_seat = -1;                  // LAZYSF2_WORLD_SEAT: the player's member index, or -1 (stock)
bool g_seed_from_env = false;
uint32_t g_env_seed = 0;

// The probe folder (the variables), else the lobby session's folder; empty outside both.
std::wstring world_files_dir() {
    if (const wchar_t* p = probe_output_dir()) return p;
    return g_session_dir;
}

// What an Accept armed for the next start call. Menu and flight start run on the game's main thread, but the start
// hook and the getter read it without assuming that.
struct Armed {
    bool on = false;
    const void* msn = nullptr;
    uint32_t seed = 0;
    int number = 0;              // NNN of the manifest
    WorldSidecar sidecar;        // Save: what was written; Load: what is forced
    std::wstring msn_path, sidecar_path;
};
SRWLOCK g_lock = SRWLOCK_INIT;
Armed g_armed;  // guarded by g_lock

// The ini getter's override, active only on the thread running the armed start call.
std::atomic<DWORD> g_start_thread{0};
int g_force_density = -1, g_force_start = -1;     // Load: forced values (-1 = leave)
int g_seen_density = -1, g_seen_start = -1;       // what the getter returned during the start call

// Hooks, per image.
// The detours return what the originals return: the start returns 1 in eax, and MSN slot 32 (+0x85e0) passes that
// on to FlightEngine, which drops the flight without it. The event handler's eax is passed on for the same reason.
using NewEvent_t = int(__fastcall*)(void* page, void* edx, int ev);
using Start_t = int(__fastcall*)(void* msn);
using IniGetInt_t = int(__fastcall*)(void* ini, void* edx, const wchar_t* section, const wchar_t* key, int def);
NewEvent_t o_NewEvent = nullptr;
Start_t o_Start = nullptr;
IniGetInt_t o_IniGetInt = nullptr;
SRWLOCK g_hook_lock = SRWLOCK_INIT;
HMODULE g_sms = nullptr, g_sms_bad = nullptr, g_sm = nullptr, g_sm_bad = nullptr;  // guarded by g_hook_lock
HMODULE g_sm_areas = nullptr, g_sm_areas_bad = nullptr;           // guarded by g_hook_lock (the host's area hook)
HMODULE g_sm_log = nullptr, g_sm_log_bad = nullptr;               // guarded by g_hook_lock (the host's log hook)
HMODULE g_wm = nullptr, g_wm_bad = nullptr;                       // the same lock (the explosion queue hook)
HMODULE g_sm_buildings = nullptr, g_sm_buildings_bad = nullptr;   // the same lock (a client's building hooks)
HMODULE g_me = nullptr, g_me_bad = nullptr;  // MissionEditor.dll, same lock
using Slot32_t = int(__fastcall*)(void* msn);  // returns the start's eax, which FlightEngine checks
Slot32_t o_Slot32 = nullptr;

// Game calls (thiscall, called as fastcall with a dummy edx).
using Load_t = bool(__fastcall*)(void* msn, void* edx, const wchar_t* path);
using Save_t = void(__fastcall*)(void* msn, void* edx, const wchar_t* path);
using Generate_t = void(__fastcall*)(void* msn, void* edx, void* settings);
using Seed_t = void(__fastcall*)(void* rnd, void* edx, int seed);
using Get_t = int(__fastcall*)(void*, void*, const wchar_t*, void**);
using Release_t = void(__fastcall*)(void*, void*, const wchar_t*, void**);

// ---- guarded game access (no C++ objects in these functions: SEH) ----

// The registered MSN object if it is SingleMission's own, with Load/Save/Generate where we expect them. 0 ok,
// 1 none or another module's, 2 unexpected memory.
int get_single_msn(HMODULE exe, HMODULE sm, void** out) {
    *out = nullptr;
    __try {
        void* sys = at_rva(exe, kRvaSys);
        void** vt = *static_cast<void***>(sys);
        if (vt != at_rva(exe, kRvaSysVtable)) return 2;
        void* msn = nullptr;
        if (!reinterpret_cast<Get_t>(vt[kSlotGet / sizeof(void*)])(sys, nullptr, L"MSN", &msn) || !msn) return 1;
        const bool ours = msn == at_rva(sm, kRvaMsn);
        // Release zeroes the pointer it is given, so compare first.
        reinterpret_cast<Release_t>(vt[kSlotRelease / sizeof(void*)])(sys, nullptr, L"MSN", &msn);
        if (!ours) return 1;
        msn = at_rva(sm, kRvaMsn);
        void** mvt = *static_cast<void***>(msn);
        if (mvt != at_rva(sm, kRvaMsnVtable)) return 2;
        if (mvt[0] != at_rva(sm, kRvaLoad) || mvt[1] != at_rva(sm, kRvaSave) || mvt[4] != at_rva(sm, kRvaGenerate))
            return 2;
        *out = at_rva(sm, kRvaMsn);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

// The RND object, if it is what we expect.
void* get_rnd(HMODULE exe) {
    __try {
        void* rnd = at_rva(exe, kRvaRnd);
        void** vt = *static_cast<void***>(rnd);
        if (vt != at_rva(exe, kRvaRndVtable) || vt[0] != at_rva(exe, kRvaRndSeed)) return nullptr;
        return rnd;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

bool call_seed(void* rnd, uint32_t seed) {
    __try {
        reinterpret_cast<Seed_t>((*static_cast<void***>(rnd))[0])(rnd, nullptr, static_cast<int>(seed));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_rnd(void* rnd, int* index, int* seed) {
    __try {
        std::memcpy(index, static_cast<const BYTE*>(rnd) + kRndIndex, sizeof(*index));
        std::memcpy(seed, static_cast<const BYTE*>(rnd) + kRndSeedValue, sizeof(*seed));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// 0 ok, 1 the call faulted.
int call_save(void* msn, const wchar_t* path) {
    briefing_seat_restore("before the mission is saved");  // Save writes PlayerMissionID from the live player flight
    __try {
        reinterpret_cast<Save_t>((*static_cast<void***>(msn))[1])(msn, nullptr, path);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 1;
    }
}

// 0 loaded, 1 Load returned false, 2 the call faulted.
int call_load(void* msn, const wchar_t* path) {
    briefing_seat_restore("before the mission is loaded");  // a failed Load must not leave the seat applied
    __try {
        return reinterpret_cast<Load_t>((*static_cast<void***>(msn))[0])(msn, nullptr, path) ? 0 : 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

bool call_generate(void* msn, void* settings) {
    __try {
        reinterpret_cast<Generate_t>((*static_cast<void***>(msn))[4])(msn, nullptr, settings);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool write_density(HMODULE sm, int v) {
    __try {
        *static_cast<int*>(at_rva(sm, kRvaDensity)) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

/// <summary>A game wide string as ASCII. Theatre and aircraft names are ASCII by protocol (content_name_ok, printable_name), so a
/// non-ASCII name is deliberately made invalid here (each such character becomes '?').</summary>
void narrow(const wchar_t* w, char* out, size_t cap) {
    size_t k = 0;
    for (; k + 1 < cap && w[k]; ++k) out[k] = (w[k] >= 0x20 && w[k] < 0x7f) ? static_cast<char>(w[k]) : '?';
    out[k] = '\0';
}

struct HeaderRaw {
    char map[64], aircraft[64];
    int type, time[3], date[3], weather, start_mode, player_flight, player_member, flights;
    uint32_t player_obj;
};
bool read_header(const void* msn, HeaderRaw* h) {
    __try {
        const BYTE* m = static_cast<const BYTE*>(msn);
        const BYTE* hdr = m + kOffHeader;
        narrow(reinterpret_cast<const wchar_t*>(hdr + kHdrMap), h->map, sizeof(h->map));
        narrow(reinterpret_cast<const wchar_t*>(hdr + kHdrAircraft), h->aircraft, sizeof(h->aircraft));
        std::memcpy(&h->type, hdr + kHdrType, sizeof(int));
        std::memcpy(h->time, hdr + kHdrTime, sizeof(h->time));
        std::memcpy(h->date, hdr + kHdrDate, sizeof(h->date));
        std::memcpy(&h->weather, m + kOffWeather, sizeof(int));
        std::memcpy(&h->start_mode, m + kOffStartMode, sizeof(int));
        std::memcpy(&h->player_flight, m + kOffPlayerFlight, sizeof(int));
        std::memcpy(&h->player_member, m + kOffPlayerMember, sizeof(int));
        std::memcpy(&h->flights, m + kOffFlightCount, sizeof(int));
        std::memcpy(&h->player_obj, m + kOffPlayerObj, sizeof(uint32_t));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct SlotTable {
    const BYTE* arr;
    int count;
    int first_ground;
};
bool read_slot_table(const void* msn, SlotTable* t) {
    __try {
        const BYTE* m = static_cast<const BYTE*>(msn);
        std::memcpy(&t->count, m + kOffSlotCount, sizeof(int));
        std::memcpy(&t->arr, m + kOffSlots, sizeof(t->arr));
        int16_t fg = 0;
        std::memcpy(&fg, m + kOffFirstGroundSlot, sizeof(fg));
        t->first_ground = fg;
        return t->count >= 0 && t->count <= kMaxSlots && (t->count == 0 || t->arr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct SlotRaw {
    uint32_t formation;
    int members;
    uint32_t ids[kMaxMembers];
};
bool read_slot(const SlotTable& t, int i, SlotRaw* s) {
    __try {
        const BYTE* r = t.arr + static_cast<size_t>(i) * kSlotBytes;
        std::memcpy(&s->formation, r + kSlotFormation, sizeof(uint32_t));
        int16_t n = 0;
        std::memcpy(&n, r + kSlotMemberCount, sizeof(n));
        s->members = n < 0 ? 0 : (n > kMaxMembers ? kMaxMembers : n);
        std::memcpy(s->ids, r + kSlotMembers, sizeof(uint32_t) * static_cast<size_t>(s->members));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct Om {
    uintptr_t mgr = 0, aircraft_grp = 0, ground_grp = 0, gformation_grp = 0;
};
bool group_named(const wchar_t* w, const wchar_t* base) {
    size_t k = 0;
    for (; base[k]; ++k)
        if (w[k] != base[k]) return false;
    return !w[k] || std::wcscmp(w + k, L"Group") == 0;
}
bool read_om(HMODULE om, Om* o) {
    __try {
        const uintptr_t mgr = reinterpret_cast<uintptr_t>(at_rva(om, kManagerRva));
        if (*reinterpret_cast<const uintptr_t*>(mgr) != reinterpret_cast<uintptr_t>(at_rva(om, kManagerVtableRva)))
            return false;
        const uint32_t n = *reinterpret_cast<const uint32_t*>(mgr + kMgrGroupCount);
        const uintptr_t arr = *reinterpret_cast<const uintptr_t*>(mgr + kMgrGroups);
        if (!arr || n > kMaxGroups) return false;
        o->mgr = mgr;
        for (uint32_t i = 0; i < n; ++i) {
            const uintptr_t grp = arr + i * kGroupStride;
            const wchar_t* nm = *reinterpret_cast<const wchar_t* const*>(grp);
            if (!nm) continue;
            if (group_named(nm, L"Aircraft")) o->aircraft_grp = grp;
            else if (group_named(nm, L"GroundObject")) o->ground_grp = grp;
            else if (group_named(nm, L"GroundFormation")) o->gformation_grp = grp;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct ObjRaw {
    char type[64];
    uint32_t flags;
    double pos[3];
    float ang[3];
};
// The object an id names (group = id >> 24, slot = id & 0xffffff), read but never kept. False if it names none.
bool read_object(const Om& o, uint32_t id, ObjRaw* r) {
    __try {
        if (id == 0xffffffffu || !o.mgr) return false;
        const uint32_t ngroups = *reinterpret_cast<const uint32_t*>(o.mgr + kMgrGroupCount);
        const uintptr_t arr = *reinterpret_cast<const uintptr_t*>(o.mgr + kMgrGroups);
        const uint32_t gi = id >> 24, slot = id & 0xffffff;
        if (!arr || gi >= ngroups || gi >= kMaxGroups) return false;
        const uintptr_t grp = arr + gi * kGroupStride;
        const uint32_t count = *reinterpret_cast<const uint32_t*>(grp + kGrpCount);
        const uintptr_t* slots = *reinterpret_cast<const uintptr_t* const*>(grp + kGrpSlots);
        if (!slots || slot >= count || slot >= kMaxGroupSlots) return false;
        const BYTE* obj = reinterpret_cast<const BYTE*>(slots[slot]);
        if (!obj) return false;
        std::memcpy(&r->flags, obj + kObjFlags, sizeof(uint32_t));
        std::memcpy(r->pos, obj + kObjPos, sizeof(r->pos));
        std::memcpy(r->ang, obj + kObjAngles, sizeof(r->ang));
        r->type[0] = '\0';
        const BYTE* rec = nullptr;
        if (grp == o.aircraft_grp) std::memcpy(&rec, obj + kAircraftData, sizeof(rec));
        else if (grp == o.ground_grp) std::memcpy(&rec, obj + kGroundTypeRec, sizeof(rec));
        if (rec) narrow(reinterpret_cast<const wchar_t*>(rec + kTypeName), r->type, sizeof(r->type));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct AreaRaw {
    int16_t active;
    double pos[2];
    int n_placed;
    const BYTE* const* placed;
};
bool read_areas_head(const void* msn, const BYTE** arr, int* count) {
    __try {
        const BYTE* owner = static_cast<const BYTE*>(msn) + kOffTargets;
        std::memcpy(count, owner + kOffAreaCount, sizeof(int));
        std::memcpy(arr, owner + kOffAreaArray, sizeof(*arr));
        return *count >= 0 && *count <= kMaxAreas && (*count == 0 || *arr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool read_area(const BYTE* arr, int i, AreaRaw* a) {
    __try {
        const BYTE* rec = arr + static_cast<size_t>(i) * kAreaBytes;
        std::memcpy(&a->active, rec + kAreaActive, sizeof(a->active));
        std::memcpy(a->pos, rec + kAreaPos, sizeof(a->pos));
        std::memcpy(&a->n_placed, rec + kAreaPlacedCount, sizeof(int));
        std::memcpy(&a->placed, rec + kAreaPlaced, sizeof(a->placed));
        return a->n_placed >= 0 && a->n_placed <= kMaxPlaced && (a->n_placed == 0 || a->placed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
struct PlacedRaw {
    int index;
    float off[2];
    const void* model;
    uint32_t id;
    const void* obj;
};
bool read_placed(const AreaRaw& a, int j, PlacedRaw* p) {
    __try {
        const BYTE* rec = a.placed[j];
        if (!rec) return false;
        std::memcpy(&p->index, rec + kPlacedIndex, sizeof(int));
        std::memcpy(p->off, rec + kPlacedOffset, sizeof(p->off));
        std::memcpy(&p->model, rec + kPlacedModel, sizeof(p->model));
        std::memcpy(&p->id, rec + kPlacedId, sizeof(uint32_t));
        std::memcpy(&p->obj, rec + kPlacedObj, sizeof(p->obj));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- files ----

bool write_text(const std::wstring& path, const std::string& text, bool create_new) {
    if (path.size() >= MAX_PATH) return false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, create_new ? CREATE_NEW : CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
                    written == text.size();
    CloseHandle(f);
    return ok;
}

bool read_text(const std::wstring& path, std::string* out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart >= 0 && size.QuadPart < 65536;
    if (ok) {
        out->resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = out->empty() || (ReadFile(f, out->data(), static_cast<DWORD>(out->size()), &got, nullptr) &&
                              got == out->size());
    }
    CloseHandle(f);
    return ok;
}

bool read_bytes(const std::wstring& path, std::vector<uint8_t>* out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart <= net::kMissionMaxRaw;
    if (ok) {
        out->resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = ReadFile(f, out->data(), static_cast<DWORD>(out->size()), &got, nullptr) && got == out->size();
    }
    CloseHandle(f);
    return ok;
}

bool write_bytes(const std::wstring& path, const std::vector<uint8_t>& data) {
    if (path.size() >= MAX_PATH) return false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
                    written == data.size();
    CloseHandle(f);
    return ok;
}

bool file_exists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// The next free NNN over the world_* files in the probe folder.
int next_number(const std::wstring& dir) {
    int best = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\world_*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const int n = world_file_number(fd.cFileName);
            if (n > best) best = n;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return best + 1;
}

std::wstring numbered(const std::wstring& dir, int n, const wchar_t* suffix) {
    wchar_t name[64];
    swprintf_s(name, L"\\world_%03d%ls", n, suffix);
    return dir + name;
}

std::string file_name_of(const std::wstring& path) {
    const size_t s = path.find_last_of(L'\\');
    const std::wstring w = s == std::wstring::npos ? path : path.substr(s + 1);
    std::string out;
    for (wchar_t c : w) out += (c >= 0x20 && c < 0x7f) ? static_cast<char>(c) : '?';
    return out;
}

void fill_sidecar_from_header(const HeaderRaw& h, WorldSidecar* s) {
    s->theatre = h.map;
    s->aircraft = h.aircraft;
    s->mission_type = h.type;
    s->year = h.date[0], s->month = h.date[1], s->day = h.date[2];
    s->hour = h.time[0], s->minute = h.time[1], s->second = h.time[2];
    s->weather = h.weather;
}

uint32_t pick_seed() {
    if (g_seed_from_env) return g_env_seed;
    return (GetTickCount() ^ (GetCurrentProcessId() << 16)) & 0x7fffffff;
}

// ---- the flows ----

struct Ctx {
    HMODULE exe, sm;
    void* msn;
    void* rnd;
};

bool resolve(Ctx* c, const char* when) {
    c->exe = GetModuleHandleW(nullptr);
    c->sm = GetModuleHandleW(L"SingleMission.dll");
    static bool exe_checked = false, exe_ok = false;
    if (!exe_checked) {
        exe_checked = true;
        exe_ok = is_expected_build(c->exe, kExeStamp, kExeSize, "StrikeFighters2.exe");
    }
    if (!exe_ok || !c->sm) {
        LOG("world: %s: refused (%s)", when, !exe_ok ? "unexpected exe build" : "SingleMission.dll not loaded");
        return false;
    }
    if (!is_expected_build(c->sm, kSmStamp, kSmSize, "SingleMission.dll")) {
        LOG("world: %s: refused (unexpected SingleMission.dll build)", when);
        return false;
    }
    const int r = get_single_msn(c->exe, c->sm, &c->msn);
    if (r != 0) {
        LOG("world: %s: refused (%s)", when,
            r == 1 ? "the running mission is not SingleMission's (campaign or instant action?)"
                   : "SingleMission's MSN object or its vtable is not as expected");
        return false;
    }
    c->rnd = get_rnd(c->exe);
    if (!c->rnd) {
        LOG("world: %s: refused (the RND service is not as expected)", when);
        return false;
    }
    return true;
}

// After a failed Load the mission is cleared: generate it again from the page's settings so the player can still fly.
void regenerate(const Ctx& c, void* page) {
    if (!page) {  // the lobby's briefing load has no New page to generate from
        LOG("world: ERR the mission could not be loaded and there is no page to generate one; do not fly it");
        return;
    }
    void* settings = static_cast<BYTE*>(page) + kPageSettings;
    if (call_generate(c.msn, settings)) LOG("world: generated the mission again from the New page's settings");
    else LOG("world: ERR regenerating the mission faulted; do not fly this mission");
}

// The Load page's chosen file as an absolute path (a relative one is under the game folder).
bool read_page_path(const void* page, wchar_t* out, size_t cap) {
    __try {
        wcsncpy_s(out, cap, reinterpret_cast<const wchar_t*>(static_cast<const BYTE*>(page) + kLoadPagePath), _TRUNCATE);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool load_page_path(const void* page, wchar_t* out, size_t cap) {
    if (!read_page_path(page, out, cap) || !out[0]) return false;
    const bool absolute = (out[1] == L':') || (out[0] == L'\\' && out[1] == L'\\');
    if (absolute) return true;
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wchar_t* slash = n && n < MAX_PATH ? wcsrchr(exe, L'\\') : nullptr;
    if (!slash) return false;
    slash[1] = L'\0';
    std::wstring full = std::wstring(exe) + (out[0] == L'.' && out[1] == L'\\' ? out + 2 : out);
    if (full.size() >= cap) return false;
    wcsncpy_s(out, cap, full.c_str(), _TRUNCATE);
    return true;
}

void publish_mission(const Armed& a);  // below, with the start
bool g_publish_ok = false;  // the last publish_mission took (the host's table is for the mission it published)

std::string g_armed_shared;  // host: the shared= lines of the mission armed and published (empty: not filtered)
SharedTypes g_host_shared;   // ... and the set itself

// Host: what the published mission uses and the ground object pool it was hashed from, for the check of each joined
// pilot's inventory (host_mission_lacks). The menu thread writes and reads them.
struct HostMissionContent {
    uint32_t id = 0;
    uint32_t seq = 0;  // counts publications: a cached check is for one of them
    bool pool_is_shared = false;
    std::vector<ContentEntry> entries;
    std::vector<std::string> pool;
};
HostMissionContent g_host_content;

// Host, before the New page generates while pilots are joined: the generator (and the load and start after it) may
// pick only the types every joined pilot's inventory has with the same hash. Not ready or not as expected: the
// mission is generated unfiltered, and the per-mission check keeps out any pilot it does not fit.
//
// ground_only: for a mission the host did not generate (Load page, Mission Editor): only the ground objects picked at
// run time are limited to the shared set; aircraft are not, so the saved flights load as saved.
void prepare_host_filter(bool ground_only = false) {
    g_armed_shared.clear();
    g_host_shared = SharedTypes{};
    gen_filter_clear();
    net::HostCore::LobbyView v;
    if (!host_lobby_view(&v) || v.clients == 0) {
        LOG("world: shared content: no pilots are joined; the mission is not filtered (the per-mission check decides)");
        return;
    }
    std::vector<ContentEntry> mine;
    std::string why;
    if (!gen_inventory(&mine, &why) || mine.empty()) {
        LOG("world: shared content: this PC's inventory is not ready%s%s; the mission is generated unfiltered",
            why.empty() ? "" : ": ", why.c_str());
        return;
    }
    std::vector<std::vector<net::InventoryEntry>> theirs;
    std::vector<std::string> waiting;
    host_lobby_inventories(&theirs, &waiting);
    if (!waiting.empty()) {
        std::string names;
        for (const auto& n : waiting) names += (names.empty() ? "" : ", ") + n;
        LOG("world: shared content: no inventory yet from %s; they are not counted (the per-mission check decides)", names.c_str());
    }
    std::vector<std::vector<ContentEntry>> all{mine};
    for (const auto& inv : theirs) {
        std::vector<ContentEntry> e;
        e.reserve(inv.size());
        for (const auto& w : inv) e.push_back({static_cast<char>(w.kind), w.name, w.hash});
        all.push_back(std::move(e));
    }
    SharedTypes shared = intersect_inventories(all, ground_only);
    if (ground_only && shared.ground.empty()) {
        LOG("world: shared content: the joined PCs share no ground object type; the mission is not filtered (the "
            "per-mission check decides)");
        return;
    }
    if (!gen_filter_apply(shared, &why)) {
        LOG("world: shared content: the filter is unavailable (%s); the mission is generated unfiltered", why.c_str());
        return;
    }
    g_host_shared = shared;
    g_armed_shared = format_shared(shared);
    if (ground_only)
        LOG("world: shared content: the ground objects this mission picks come from the %zu types every PC has (%zu "
            "inventories); aircraft are not limited", shared.ground.size(), all.size());
    else
        LOG("world: shared content: generating from %zu aircraft and %zu ground object types every PC has (%zu inventories)",
            shared.aircraft.size(), shared.ground.size(), all.size());
}

// Host: the game's copy of the published mission is loaded again from the file with the route table put on, when the table
// holds entries it lacks. The file the host published is not touched (its content id must stay); the aircraft edits are
// sent before and applied after, as on a pilot's reload. Menu thread.
bool host_reload_routes(const Ctx& c, const char* why) {
    if (net_session_role() != NetRole::Host || !g_publish_ok || !g_published_id || !route_reload_due(g_published_id)) return false;
    AcquireSRWLockShared(&g_lock);
    const bool armed = g_armed.on && g_armed.msn == c.msn;
    const std::wstring path = g_armed.msn_path;
    const uint32_t seed = g_armed.seed;
    ReleaseSRWLockShared(&g_lock);
    if (!armed || path.empty()) return false;
    loadout_moment("before the mission is loaded again");
    const std::wstring load_path = route_apply_to_file(path, g_published_id).wstring();
    call_seed(c.rnd, seed);
    int lr = call_load(c.msn, load_path.c_str());
    if (lr != 0 && load_path != path) {
        LOG("world: ERR host: MSN Load of %ls %s; loading the published file without the route edits", load_path.c_str(),
            lr == 1 ? "returned false" : "faulted");
        route_load_ok();  // tried: the ERR is said once, not at every Briefing
        route_apply_to_file(path, 0);
        call_seed(c.rnd, seed);
        lr = call_load(c.msn, path.c_str());
    } else if (lr == 0) {
        route_load_ok();
    }
    if (lr != 0) {
        LOG("world: ERR host: the mission could not be loaded again; do not fly this mission");
        return false;
    }
    LOG("world: host: the mission is loaded again with the route edits (%s)", why);
    loadout_loaded(g_published_id);
    return true;
}

// source: null for the generated mission (written by MSN Save); else the Load page's file, copied byte for byte (loose
// or from a cat, through the exe's file manager) so hand-made keys survive.
void accept_save(const Ctx& c, void* page, const wchar_t* source) {
    const std::wstring dir = world_files_dir();
    if (dir.empty()) {
        LOG("world: save refused (no folder for the world files)");
        return;
    }
    const int n = next_number(dir);
    const std::wstring msn_path = numbered(dir, n, L".msn");
    const std::wstring side_path = world_companion_path(msn_path, L".sidecar.txt");
    if (side_path.size() >= MAX_PATH) {
        LOG("world: save refused (probe folder path too long)");
        return;
    }
    if (source) {
        std::vector<uint8_t> bytes;
        if (!read_game_file(source, bytes) || bytes.empty() || bytes.size() > net::kMissionMaxRaw ||
            !write_bytes(msn_path, bytes)) {
            LOG("world: ERR could not copy the Load page's mission %ls to %ls; flying it unshared", source,
                msn_path.c_str());
            return;
        }
    } else if (call_save(c.msn, msn_path.c_str()) != 0) {
        LOG("world: ERR MSN Save faulted for %ls", msn_path.c_str());
        return;
    }
    if (!file_exists(msn_path)) {
        LOG("world: ERR no file at %ls; mission left as it was", msn_path.c_str());
        return;
    }
    const uint32_t seed = pick_seed();
    if (!call_seed(c.rnd, seed)) {
        LOG("world: ERR RND Seed faulted; mission left as generated");
        return;
    }
    const int lr = call_load(c.msn, msn_path.c_str());
    if (lr != 0) {
        LOG("world: ERR MSN Load of %ls %s", msn_path.c_str(), lr == 1 ? "returned false" : "faulted");
        if (source) {
            if (call_load(c.msn, source) == 0) LOG("world: loaded the Load page's mission again from %ls", source);
            else LOG("world: ERR loading %ls again failed; do not fly this mission", source);
        } else {
            regenerate(c, page);
        }
        return;
    }
    HeaderRaw h{};
    WorldSidecar s;
    s.msn = file_name_of(msn_path);
    s.seed = seed;
    s.has_seed = true;
    if (read_header(c.msn, &h)) fill_sidecar_from_header(h, &s);
    if (!write_text(side_path, format_sidecar(s), false)) LOG("world: ERR could not write %ls", side_path.c_str());
    LOG("world: saved the %s mission to %ls (theatre %s, %s, %04d-%02d-%02d %02d:%02d, weather %d), seed %lu, "
        "reloaded it from the file; sidecar %ls",
        source ? "Load page's" : "generated", msn_path.c_str(), s.theatre.c_str(), s.aircraft.c_str(), s.year, s.month, s.day, s.hour, s.minute,
        s.weather, static_cast<unsigned long>(seed), side_path.c_str());
    AcquireSRWLockExclusive(&g_lock);
    g_armed = Armed{true, c.msn, seed, n, s, msn_path, side_path};
    ReleaseSRWLockExclusive(&g_lock);
    // A lobby session shares the mission now, in the menus, so the clients can read its briefing before the flight: the
    // two values the start reads (density, mission start) come from the same Options.ini it reads them from. The start
    // records them again and publishes the same mission.
    if (net_session_role() == NetRole::Host) {
        Armed early{true, c.msn, seed, n, s, msn_path, side_path};
        if (game_option_int(L"GraphicsOptions", L"GroundObjectDensity", &early.sidecar.density) &&
            game_option_int(L"GameplayOptions", L"MissionStart", &early.sidecar.mission_start) &&
            write_text(side_path, format_sidecar(early.sidecar), false)) {
            publish_mission(early);
            LOG("world: shared at Accept (density %d, mission start %d)", early.sidecar.density, early.sidecar.mission_start);
            const bool reloaded = g_publish_ok && host_reload_routes(c, "the mission was lined up");
            if (!reloaded) loadout_loaded(g_publish_ok ? g_published_id : 0);  // the aircraft are the file's again; the table is for this mission
            return;
        }
        LOG("world: not shared at Accept (Options.ini density or mission start not readable); shared at the start");
    }
    loadout_loaded(0);
}

uint32_t g_content_id = 0;      // join: the fetched mission whose content list was checked
std::string g_content_diff;     // ... and what this PC lacks or has otherwise (empty: all there)
std::string g_content_sidecar;  // ... and its sidecar
uint32_t g_content_failed_id = 0;  // join: the mission that arrived but could not be unpacked or written here
std::string g_content_fail;     // ... and why

// Join, lobby session: the seat the host's book gives this pilot now (it may have changed since the mission arrived;
// the host repeats it in every roster and offer). Menu thread.
void apply_lobby_seat() {
    if (!g_join || g_seat_from_env || !g_fetch || !g_lobby_hash) return;
    net::LobbyRosterMsg r{};
    uint32_t rtt = 0;
    const bool have = g_fetch->roster(&r, &rtt);
    const int seat = lobby_seat_now(have, r.your_seat, static_cast<uint8_t>(g_fetch->latest_seat()), g_seat);
    if (seat == g_seat) return;
    if (seat < 0)
        LOG("world: join: the lobby gives us no seat now (was %d)", g_seat);
    else
        LOG("world: join: the lobby seat is %d (flight %d, member %d; was %d)", seat, seat / net::kSeatMembers,
            seat % net::kSeatMembers, g_seat);
    g_seat = seat;
}

// Join: a mission fetched from the host becomes the file to load (written to the probe folder as world_NNN.msn and
// its sidecar, so Load reads it by path as for LAZYSF2_WORLD_LOAD). Menu thread.
bool theatre_installed(const std::string& theatre);

/// <summary>mission_content_check, after selecting the mission's theatre when this PC has it: its files are in its cat,
/// which the game mounts only for the selected theatre (see lazy-sf2-recon: recon-notes, lobby content check). When the
/// selection is not possible yet, the check waits (kContentNotReady) rather than report the theatre missing.</summary>
std::string content_check_here(const std::string& sidecar) {
    static std::string logged;  // selected at every check (another theatre may have been selected since): logged on change
    WorldSidecar side;
    std::string err;
    const bool parsed = parse_sidecar(sidecar, &side, &err);
    const bool installed = parsed && !side.theatre.empty() && theatre_installed(side.theatre);
    if (!installed) {
        const std::string note = "?" + side.theatre;
        if (logged != note) {
            logged = note;
            LOG("world: join: no theatre selected for the content check: %s",
                !parsed ? ("the sidecar did not parse (" + err + ")").c_str()
                : side.theatre.empty() ? "the sidecar names no theatre"
                                       : (side.theatre + " is not in Terrains (no folder, no cat, not in the player's "
                                                         "folder)").c_str());
        }
    }
    if (installed) {
        const bool ok = lobby_select_theatre(side.theatre);
        const std::string note = (ok ? "+" : "-") + side.theatre;
        if (logged != note) {
            logged = note;
            if (ok)
                LOG("world: join: theatre %s selected for the content check", side.theatre.c_str());
            else
                LOG("world: join: theatre %s cannot be selected yet; its content is checked once it can be",
                    side.theatre.c_str());
        }
        if (!ok) return std::string(1, kContentNotReady);
    }
    return mission_content_check(sidecar);
}

void take_fetched_mission() {
    if (!g_fetch) return;
    std::vector<uint8_t> packed, msn;
    net::MissionOfferMsg offer{};
    if (!g_fetch->take(&packed, &offer)) {
        // Nothing new: the file we hold is still good only if it is the host's current mission.
        const uint32_t latest = g_fetch->latest_id();
        if (!g_load_path.empty() && latest != 0 && latest != g_fetched_id) {
            LOG("world: join: the host changed its mission (0x%08lx) and it has not arrived yet; this Accept flies the "
                "generated mission", static_cast<unsigned long>(latest));
            g_load_path.clear();
            g_fetched_id = 0;
        } else if (g_load_path.empty()) {
            LOG("world: join: no mission from the host yet; this Accept flies the generated mission");
        }
        return;
    }
    std::string sidecar;
    const char* why = "";
    if (!net::unpack_mission(packed, offer.mission_id, offer.raw_bytes, &sidecar, &msn, &why)) {
        LOG("world: join: the host's mission 0x%08lx is unusable (%s)", static_cast<unsigned long>(offer.mission_id), why);
        g_content_failed_id = offer.mission_id;
        g_content_fail = std::string("it did not unpack (") + why + ")";
        return;
    }
    g_fetched_flights = net::lobby_flights(net::friendly_flights(msn));  // for the lobby's flight list, whatever happens to the file below
    g_fetched_flights_id = offer.mission_id;
    const std::wstring dir = world_files_dir();
    if (dir.empty()) {
        LOG("world: join: no folder for the world files; the host's mission is not kept");
        g_content_failed_id = offer.mission_id;
        g_content_fail = "no folder for the session files";
        return;
    }
    const int n = next_number(dir);
    const std::wstring msn_path = numbered(dir, n, L".msn");
    const std::wstring side_path = world_companion_path(msn_path, L".sidecar.txt");
    if (!write_bytes(msn_path, msn) || !write_text(side_path, sidecar, true)) {
        LOG("world: ERR join: could not write %ls or its sidecar", msn_path.c_str());
        g_content_failed_id = offer.mission_id;
        g_content_fail = "its files could not be written";
        return;
    }
    route_mission_held(offer.mission_id, msn);  // the file as received: the route edits are put on a copy of it
    if (g_lobby_hash) {
        g_content_diff = content_check_here(sidecar);
        g_content_id = offer.mission_id;
        g_content_sidecar = sidecar;  // kept: a check that waits for this PC's type list runs again later
        if (g_content_diff.empty())
            LOG("world: join: this PC has everything the host's mission 0x%08lx uses", static_cast<unsigned long>(offer.mission_id));
        else if (g_content_diff.size() == 1 && g_content_diff[0] == kContentNotReady)
            LOG("world: join: the host's mission 0x%08lx is checked once this PC's type list is built",
                static_cast<unsigned long>(offer.mission_id));
        else
            LOG("world: join: the host's mission 0x%08lx uses content this PC lacks or has otherwise: %s",
                static_cast<unsigned long>(offer.mission_id), g_content_diff.c_str());
    }
    if (offer.seat == net::kNoSeat && !g_seat_from_env) {
        LOG("world: join: the host has no free seat for us; flying the generated mission");
        return;
    }
    g_load_path = msn_path;
    g_fetched_id = offer.mission_id;
    g_host_seat = offer.host_seat == net::kNoSeat ? 0 : offer.host_seat;
    if (!g_seat_from_env) g_seat = offer.seat;
    LOG("world: join: the host's mission 0x%08lx is %ls (%zu bytes); we fly seat %d (%s), the host seat %d",
        static_cast<unsigned long>(offer.mission_id), msn_path.c_str(), msn.size(), g_seat,
        g_seat_from_env ? "LAZYSF2_WORLD_SEAT" : "assigned by the host", g_host_seat);
    apply_lobby_seat();
}

// The New page's settings theatre (+0x210, a wide string of MAX_PATH), read or written. SEH only.
bool page_theatre(void* page, char* out, size_t cap) {
    __try {
        narrow(reinterpret_cast<const wchar_t*>(static_cast<const BYTE*>(page) + kPageSettings + kHdrMap), out, cap);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Whether this PC has the theatre: its ini in the game's or the user's Terrains folder (loose, or in a cat).
bool theatre_installed(const std::string& theatre) {
    if (theatre.empty()) return false;
    const std::wstring t = text::utf8_to_wide(theatre);
    std::vector<uint8_t> bytes;
    wchar_t exe[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::wstring dir(exe);
        dir.resize(dir.find_last_of(L'\\'));
        const std::wstring game = dir + L"\\Terrains\\" + t;
        const DWORD a = GetFileAttributesW(game.c_str());
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return true;
        // A stock theatre is Terrains\<name>.cat, no folder; the game lists it from that cat and mounts it only when
        // the theatre is selected. See lazy-sf2-recon: recon-notes, the terrain list manager.
        const DWORD c = GetFileAttributesW((game + L".cat").c_str());
        if (c != INVALID_FILE_ATTRIBUTES && !(c & FILE_ATTRIBUTE_DIRECTORY)) return true;
        if (read_game_file(game + L"\\" + t + L".ini", bytes)) return true;  // also finds a stock theatre in a cat
    }
    PWSTR saved = nullptr;
    bool ok = false;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_SavedGames, 0, nullptr, &saved)) && saved) {
        const std::wstring user = std::wstring(saved) + L"\\ThirdWire\\StrikeFighters2\\Terrains\\" + t;
        const DWORD a = GetFileAttributesW(user.c_str());
        ok = (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) || read_game_file(user + L"\\" + t + L".ini", bytes);
    }
    CoTaskMemFree(saved);
    return ok;
}

bool g_join_no_theatre = false;  // join: the host's mission is in a theatre this PC does not have

void accept_load(const Ctx& c, void* page, bool new_page) {
    if (g_join) take_fetched_mission();
    g_join_no_theatre = false;
    if (g_load_path.empty()) return;
    const std::wstring side_path = world_companion_path(g_load_path, L".sidecar.txt");
    std::string text, err;
    WorldSidecar s;
    if (!file_exists(g_load_path)) {
        LOG("world: load refused (no file %ls); flying the generated mission", g_load_path.c_str());
        return;
    }
    if (!read_text(side_path, &text) || !parse_sidecar(text, &s, &err)) {
        LOG("world: load refused (sidecar %ls: %s); flying the generated mission", side_path.c_str(),
            err.empty() ? "unreadable" : err.c_str());
        return;
    }
    // A mission the host generated from shared content: this PC's load and start pick from the same set, which
    // this PC's records must give in the host's order (else the picks from one seed differ).
    if (const SharedTypes shared = parse_shared(text); !shared.empty()) {
        std::string why;
        std::vector<ContentEntry> inv;
        if (!gen_inventory(&inv, &why) || inv.empty()) {
            LOG("world: load REFUSED: this PC's types are not listed yet%s%s; flying the generated mission",
                why.empty() ? "" : ": ", why.c_str());
            return;
        }
        if (const std::string order = verify_shared_order(shared, inv); !order.empty()) {
            LOG("world: load REFUSED: the host's shared types do not match this PC's (%s); flying the generated mission",
                order.c_str());
            return;
        }
        if (!gen_filter_apply(shared, &why)) {
            LOG("world: load REFUSED: the host's mission was generated from shared content and the filter is unavailable "
                "here (%s); flying the generated mission", why.c_str());
            return;
        }
    } else {
        gen_filter_clear();
    }
    if (s.density < 0) {
        LOG("world: load refused (sidecar has no density: the saving launch never started that mission); flying "
            "the generated mission");
        return;
    }
    // The flight's terrain is the theatre selected on the New page (the menu's own choice; neither the page's
    // settings field, a new Generate nor MSN Load changes it: live check 2026-11-27), so a mission in another theatre
    // would fly on the wrong terrain. Refuse it and say what to do.
    char have[64] = {};
    if (new_page && !s.theatre.empty() && page_theatre(page, have, sizeof(have)) && s.theatre != have) {
        const bool installed = theatre_installed(s.theatre);
        if (g_join && !installed) g_join_no_theatre = true;
        LOG("world: load REFUSED: the mission is in theatre %s, the New page is on %s. %s; flying the generated mission%s",
            s.theatre.c_str(), have,
            installed ? "Select that theatre on the New page and Accept again" : "That theatre is not installed on this PC",
            g_join ? (installed ? " (the host's session will refuse it)" : ", and leaving the host's session when it welcomes us") : "");
        return;
    }
    if (!call_seed(c.rnd, s.seed)) {
        LOG("world: ERR RND Seed faulted; flying the generated mission");
        return;
    }
    // The lobby's route edits go on a copy of the fetched file; the file itself stays as the host sent it.
    const std::wstring load_path = g_join ? route_apply_to_file(g_load_path, g_fetched_id).wstring() : g_load_path;
    int lr = call_load(c.msn, load_path.c_str());
    if (lr != 0 && load_path != g_load_path) {
        LOG("world: ERR MSN Load of %ls %s; loading the host's file without the route edits", load_path.c_str(),
            lr == 1 ? "returned false" : "faulted");
        route_apply_to_file(g_load_path, 0);
        lr = call_load(c.msn, g_load_path.c_str());
    } else if (lr == 0) {
        route_load_ok();
    }
    if (lr != 0) {
        LOG("world: ERR MSN Load of %ls %s", g_load_path.c_str(), lr == 1 ? "returned false" : "faulted");
        regenerate(c, page);
        return;
    }
    HeaderRaw h{};
    if (read_header(c.msn, &h) && s.theatre != h.map)
        LOG("world: WARNING the loaded mission's theatre is %s, the sidecar says %s", h.map, s.theatre.c_str());
    const std::wstring dir = world_files_dir();
    const int n = next_number(dir);
    LOG("world: loaded %ls instead of the generated mission (theatre %s, %s, %04d-%02d-%02d %02d:%02d, weather %d), "
        "seed %lu; at the start: density %d, mission start %d",
        g_load_path.c_str(), h.map, h.aircraft, h.date[0], h.date[1], h.date[2], h.time[0], h.time[1], h.weather,
        static_cast<unsigned long>(s.seed), s.density, s.mission_start);
    AcquireSRWLockExclusive(&g_lock);
    g_armed = Armed{true, c.msn, s.seed, n, s, g_load_path, side_path};
    ReleaseSRWLockExclusive(&g_lock);
}

int __fastcall h_NewEvent(void* page, void* edx, int ev) {
    DetourGuard guard;
    if (guard.closing()) return o_NewEvent(page, edx, ev);
    if (g_mode == Mode::Save && (ev == kEventAccept || ev == kEventFly) && net_session_role() == NetRole::Host)
        prepare_host_filter();  // before the page generates (inside the stock handler)
    const int r = o_NewEvent(page, edx, ev);
    if (g_mode == Mode::Off || (ev != kEventAccept && ev != kEventFly)) return r;  // Off: a lobby session has ended
    Ctx c{};
    if (!resolve(&c, "New page Accept")) return r;
    if (g_mode == Mode::Save) {
        accept_save(c, page, nullptr);
        // The player's flight is the host's own choice, not the generator's: say so when a joined PC lacks its type.
        if (!g_host_shared.empty() && !shared_has(g_host_shared.aircraft, g_armed.sidecar.aircraft))
            LOG("world: shared content: the player flight's %s is not on every joined PC; those pilots will be told they "
                "lack it (pick a shared aircraft to fly together)", g_armed.sidecar.aircraft.c_str());
    } else if (g_mode == Mode::Load) {
        accept_load(c, page, true);
    }
    return r;
}

// The Load page: a host shares the mission it chose there (a stock, saved or hand-made .MSN) as it shares a generated
// one; a client in a world join flies the host's mission instead, as on the New page.
NewEvent_t o_LoadEvent = nullptr;
int __fastcall h_LoadEvent(void* page, void* edx, int ev) {
    DetourGuard guard;
    if (guard.closing()) return o_LoadEvent(page, edx, ev);
    // Armed before the stock handler loads the file, as on the New page and on a client.
    const bool host_accept = g_mode == Mode::Save && (ev == kEventAccept || ev == kEventFly);
    if (host_accept) prepare_host_filter(true);
    const int r = o_LoadEvent(page, edx, ev);
    if (g_mode == Mode::Off || (ev != kEventAccept && ev != kEventFly)) return r;
    Ctx c{};
    if (!resolve(&c, "Load page Accept")) {
        if (host_accept) {
            g_armed_shared.clear();
            g_host_shared = SharedTypes{};
            gen_filter_clear();
        }
        return r;
    }
    if (g_mode == Mode::Save) {
        // A Load-page mission is not generated: its flights load as saved (the per-mission check decides who can fly
        // them), but the ground objects the game picks at run time come from the types every joined PC has (armed
        // above).
        wchar_t src[MAX_PATH] = {};
        if (!load_page_path(page, src, MAX_PATH)) {
            LOG("world: Load page Accept: refused (the chosen file's path is not readable)");
            return r;
        }
        accept_save(c, page, src);
    } else if (g_mode == Mode::Load) {
        accept_load(c, page, false);
    }
    return r;
}

// The Mission Editor's save routine (thiscall, one int: 0 = save under the mission's name, 1 = ask for a name; returns 1
// when saved). Its Accept calls it with 0 from its event handler right before it goes to the Hangar; Cancel's "save
// first?" calls it with 0 from elsewhere, and its Save button with 1. Only the Accept shares the mission: the editor
// edits the MSN object in place, so the same save, reload and arm as the New page's Accept is right.
using EditorSave_t = int(__fastcall*)(void* editor, void* edx, int ask_name);
EditorSave_t o_EditorSave = nullptr;
int __fastcall h_EditorSave(void* editor, void* edx, int ask_name) {
    DetourGuard guard;
    if (guard.closing()) return o_EditorSave(editor, edx, ask_name);
    briefing_seat_restore("before the editor saves the mission");
    const void* ret = _ReturnAddress();
    HMODULE me = GetModuleHandleW(L"MissionEditor.dll");
    const bool accept = !ask_name && g_mode == Mode::Save && me && ret == at_rva(me, kRvaEditorAcceptRet);
    // An edited mission is not generated: ground-only filter, as for the Load page, armed before the save.
    if (accept) prepare_host_filter(true);
    const int r = o_EditorSave(editor, edx, ask_name);
    Ctx c{};
    if (!r || !accept || !resolve(&c, "Mission Editor Accept")) {
        if (accept) {
            g_armed_shared.clear();
            g_host_shared = SharedTypes{};
            gen_filter_clear();
        }
        return r;
    }
    LOG("world: Mission Editor Accept: sharing the edited mission");
    accept_save(c, nullptr, nullptr);
    return r;
}

int __fastcall h_IniGetInt(void* ini, void* edx, const wchar_t* section, const wchar_t* key, int def) {
    DetourGuard guard;
    if (guard.closing()) return o_IniGetInt(ini, edx, section, key, def);
    const DWORD t = g_start_thread.load(std::memory_order_acquire);
    if (t == 0 || t != GetCurrentThreadId() || !section || !key) return o_IniGetInt(ini, edx, section, key, def);
    int* seen = nullptr;
    int force = -1;
    if (std::wcscmp(section, L"GraphicsOptions") == 0 && std::wcscmp(key, L"GroundObjectDensity") == 0) {
        seen = &g_seen_density;
        force = g_force_density;
    } else if (std::wcscmp(section, L"GameplayOptions") == 0 && std::wcscmp(key, L"MissionStart") == 0) {
        seen = &g_seen_start;
        force = g_force_start;
    }
    const int r = force >= 0 ? force : o_IniGetInt(ini, edx, section, key, def);
    if (seen) *seen = r;
    return r;
}

// ---- keyed spawn draws ----

// The start call's spawn decisions each read RND from an index keyed on the seed and the slot, so a PC whose creation
// pass drew more or less before (another seat, other install content) still spawns the same slots. Armed by h_Start
// on its own thread; see lazy-sf2-recon: recon-notes §30.
struct SpawnKeying {
    BYTE* rnd = nullptr;
    const BYTE* msn = nullptr;
    uintptr_t sm = 0;
    uint32_t seed = 0;
    SpawnDrawLog log;
    int faults = 0;
};
SpawnKeying g_spawn;  // the start thread only, while g_start_thread names it
using Chance_t = int(__cdecl*)(int pct);
using PlacedSetup_t = void(__fastcall*)(void* rec, void* edx, double* area_pos, float* a2, int* a3, int a4, int a5);
Chance_t o_Chance = nullptr;
PlacedSetup_t o_PlacedSetup = nullptr;

bool on_start_thread() {
    const DWORD t = g_start_thread.load(std::memory_order_acquire);
    return t != 0 && t == GetCurrentThreadId() && g_spawn.rnd;
}

// Sets the RND index for one decision. SEH only.
bool key_index(SpawnSite site, uint32_t key, int slot) {
    __try {
        uint32_t before = 0;
        std::memcpy(&before, g_spawn.rnd + kRndIndex, sizeof(before));
        const uint32_t set = spawn_draw_index(g_spawn.seed, site, key);
        std::memcpy(g_spawn.rnd + kRndIndex, &set, sizeof(set));
        g_spawn.log.add(slot, site, before, set);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The slot index (record +0x82) of the record under a list cursor of the mission. SEH only.
bool cursor_slot(size_t cursor, int* slot) {
    __try {
        const BYTE* node = *reinterpret_cast<const BYTE* const*>(g_spawn.msn + cursor);
        if (!node) return false;
        const BYTE* rec = *reinterpret_cast<const BYTE* const*>(node + kFlightNodeRec);
        if (!rec) return false;
        int16_t s = 0;
        std::memcpy(&s, rec + kFlightSlot, sizeof(s));
        *slot = s;
        return s >= 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int __cdecl h_Chance(int pct) {
    DetourGuard guard;
    if (guard.closing()) return o_Chance(pct);
    if (on_start_thread()) {
        const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress()) - g_spawn.sm;
        const SpawnSite site = ret == kRetFillerDensity  ? SpawnSite::FillerDensity
                               : ret == kRetFlightChance ? SpawnSite::Flight
                               : ret == kRetGroundChance ? SpawnSite::Ground
                                                         : SpawnSite{};
        int slot = -1;
        if (site != SpawnSite{} &&
            !(cursor_slot(site == SpawnSite::Ground ? kOffGroundCursor : kOffFlightCursor, &slot) &&
              key_index(site, static_cast<uint32_t>(slot), slot)))
            ++g_spawn.faults;
    }
    return o_Chance(pct);
}

// The placed record's key (area index << 16 | placed index +0x54), from the area position it is given. SEH only.
bool placed_key(const void* rec, const double* area_pos, uint32_t* key) {
    __try {
        const BYTE* owner = g_spawn.msn + kOffTargets;
        int count = 0;
        const BYTE* arr = nullptr;
        std::memcpy(&count, owner + kOffAreaCount, sizeof(int));
        std::memcpy(&arr, owner + kOffAreaArray, sizeof(arr));
        const BYTE* area = reinterpret_cast<const BYTE*>(area_pos) - kAreaPos;
        if (!arr || count < 1 || count > kMaxAreas || area < arr) return false;
        const size_t off = static_cast<size_t>(area - arr);
        if (off % kAreaBytes || off / kAreaBytes >= static_cast<size_t>(count)) return false;
        int index = 0;
        std::memcpy(&index, static_cast<const BYTE*>(rec) + kPlacedIndex, sizeof(int));
        *key = static_cast<uint32_t>(off / kAreaBytes) << 16 | (static_cast<uint32_t>(index) & 0xffffu);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

using MsnVoid_t = void(__fastcall*)(void* msn);
MsnVoid_t o_HelpSetup = nullptr, o_PlayerCalls = nullptr;
void __fastcall h_HelpSetup(void* msn) {
    DetourGuard guard;
    if (guard.closing()) {
        o_HelpSetup(msn);
        return;
    }
    if (on_start_thread() && !key_index(SpawnSite::HelpFlight, 0, -1)) ++g_spawn.faults;
    o_HelpSetup(msn);
}
void __fastcall h_PlayerCalls(void* msn) {
    DetourGuard guard;
    if (guard.closing()) {
        o_PlayerCalls(msn);
        return;
    }
    if (on_start_thread() && !key_index(SpawnSite::PlayerCalls, 0, -1)) ++g_spawn.faults;
    o_PlayerCalls(msn);
}

void __fastcall h_PlacedSetup(void* rec, void* edx, double* area_pos, float* a2, int* a3, int a4, int a5) {
    DetourGuard guard;
    if (guard.closing()) {
        o_PlacedSetup(rec, edx, area_pos, a2, a3, a4, a5);
        return;
    }
    if (on_start_thread()) {
        uint32_t key = 0;
        if (!(placed_key(rec, area_pos, &key) && key_index(SpawnSite::Placed, key, -1))) ++g_spawn.faults;
    }
    o_PlacedSetup(rec, edx, area_pos, a2, a3, a4, a5);
}

// After the start: the slots that spawned, one character each (key_slots' rule: a formation and members).
std::string read_spawn_map(const void* msn) {
    SlotTable t{};
    if (!read_slot_table(msn, &t)) return {};
    std::vector<bool> v;
    v.reserve(static_cast<size_t>(t.count));
    for (int i = 0; i < t.count; ++i) {
        SlotRaw s{};
        if (!read_slot(t, i, &s)) break;
        v.push_back(s.formation != 0xffffffffu && s.members > 0);
    }
    return spawn_map(v);
}
bool read_help_id(const void* msn, uint32_t* id) {
    __try {
        std::memcpy(id, static_cast<const BYTE*>(msn) + kOffHelpObj, sizeof(*id));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The help flight's type after the start ("none" without one, "?" unreadable).
std::string read_help_type(const void* msn) {
    uint32_t id = 0xffffffffu;
    if (!read_help_id(msn, &id)) return "?";
    if (id == 0xffffffffu) return "none";
    HMODULE omm = GetModuleHandleW(L"ObjectManager.dll");
    Om om;
    ObjRaw r{};
    if (!omm || !is_expected_build(omm, kOmStamp, kOmSize, "ObjectManager.dll") || !read_om(omm, &om) ||
        !read_object(om, id, &r))
        return "?";
    return r.type;
}
std::string g_spawn_map, g_spawn_draws, g_help_type;  // the last start's, for its manifest

void write_manifest(const Ctx& c, const Armed& a, int rnd_index, int rnd_seed) {
    std::vector<ManifestEntry> v;
    Om om;
    HMODULE omm = GetModuleHandleW(L"ObjectManager.dll");
    if (!omm || !is_expected_build(omm, kOmStamp, kOmSize, "ObjectManager.dll") || !read_om(omm, &om)) {
        LOG("world: ERR ObjectManager not as expected; no manifest");
        return;
    }
    uint32_t mf = 0, me = 0, mn = 0;
    aircraft_side_masks(&mf, &me, &mn);
    auto fill = [&](ManifestEntry& e, uint32_t id) {
        e.has_id = true;
        e.id = id;
        ObjRaw r{};
        if (!read_object(om, id, &r)) {
            e.state = ManifestEntry::Unresolved;
            return;
        }
        e.type = r.type;
        switch (classify_side(r.flags, mf, me, mn)) {
            case AircraftSide::Friendly: e.side = 'F'; break;
            case AircraftSide::Enemy: e.side = 'E'; break;
            case AircraftSide::Neutral: e.side = 'N'; break;
            default: e.side = '?'; break;
        }
        std::memcpy(e.pos, r.pos, sizeof(e.pos));
        e.heading = r.ang[1];
        e.has_pose = true;
    };
    SlotTable t{};
    std::string player_key = "none";
    HeaderRaw h{};
    const bool have_header = read_header(c.msn, &h);
    if (!read_slot_table(c.msn, &t)) {
        LOG("world: ERR the mission's slot table is not as expected; no manifest");
        return;
    }
    int empty_formations = 0;  // a formation with no member count: would hide its members, so it is counted
    for (int i = 0; i < t.count; ++i) {
        SlotRaw s{};
        if (!read_slot(t, i, &s)) {
            LOG("world: ERR slot %d unreadable; no manifest", i);
            return;
        }
        const char kind = i < t.first_ground ? ManifestEntry::Aircraft : ManifestEntry::Ground;
        if (s.formation == 0xffffffffu) {
            ManifestEntry e;
            e.kind = kind, e.a = i, e.b = -1, e.state = ManifestEntry::Absent;
            v.push_back(e);
            continue;
        }
        if (s.members == 0) ++empty_formations;
        for (int m = 0; m < s.members; ++m) {
            ManifestEntry e;
            e.kind = kind, e.a = i, e.b = m;
            fill(e, s.ids[m]);
            if (have_header && s.ids[m] == h.player_obj) {
                char k[32];
                std::snprintf(k, sizeof(k), "%c %03d.%02d", kind, i, m);
                player_key = k;
            }
            v.push_back(e);
        }
    }
    const BYTE* areas = nullptr;
    int n_areas = 0, populated = 0;
    if (!read_areas_head(c.msn, &areas, &n_areas)) {
        LOG("world: ERR the target areas are not as expected; manifest without placed records");
        n_areas = 0;
    }
    for (int i = 0; i < n_areas; ++i) {
        AreaRaw ar{};
        if (!read_area(areas, i, &ar)) {
            LOG("world: ERR area %d unreadable; placed records stop there", i);
            break;
        }
        if (ar.active != 1) continue;
        ++populated;
        for (int j = 0; j < ar.n_placed; ++j) {
            PlacedRaw p{};
            ManifestEntry e;
            e.kind = ManifestEntry::Placed, e.a = i, e.b = j;
            if (!read_placed(ar, j, &p)) {
                e.state = ManifestEntry::Unresolved;
                v.push_back(e);
                continue;
            }
            e.b = p.index;
            if (p.obj && p.id != 0xffffffffu) {
                fill(e, p.id);
            } else {
                e.state = p.model ? ManifestEntry::Model : ManifestEntry::None;
                // The game sums area position and offset in float (SingleMission +0x3a2c0).
                e.pos[0] = static_cast<double>(p.off[0] + static_cast<float>(ar.pos[0]));
                e.pos[1] = static_cast<double>(p.off[1] + static_cast<float>(ar.pos[1]));
                e.has_pose = true;
            }
            v.push_back(e);
        }
    }
    std::vector<std::string> header;
    char b[512];
    SYSTEMTIME st;
    GetLocalTime(&st);
    header.push_back("# Lazy SF2 Patch world manifest (developer tool). Lines starting with # differ per run.");
    std::snprintf(b, sizeof(b), "# mode=%s file=%s written=%04d-%02d-%02d %02d:%02d:%02d",
                  g_mode == Mode::Save ? "save" : "load", file_name_of(a.msn_path).c_str(), st.wYear, st.wMonth,
                  st.wDay, st.wHour, st.wMinute, st.wSecond);
    header.push_back(b);
    std::snprintf(b, sizeof(b), "H theatre=%s aircraft=%s mission_type=%d date=%04d-%02d-%02d time=%02d:%02d:%02d "
                  "weather=%d", h.map, h.aircraft, h.type, h.date[0], h.date[1], h.date[2], h.time[0], h.time[1],
                  h.time[2], h.weather);
    header.push_back(b);
    std::snprintf(b, sizeof(b), "H seed=%lu density=%d mission_start=%d start_mode=%d",
                  static_cast<unsigned long>(a.seed), g_seen_density, g_seen_start, h.start_mode);
    header.push_back(b);
    std::snprintf(b, sizeof(b), "H rnd_index_after=%d rnd_seed_after=%d", rnd_index, rnd_seed);
    header.push_back(b);
    header.push_back("H spawn_map=" + g_spawn_map);
    header.push_back("H help_flight=" + g_help_type);
    header.push_back("H slot_draws=" + g_spawn_draws);
    std::snprintf(b, sizeof(b), "H player=%s flight=%d member=%d", player_key.c_str(), h.player_flight,
                  h.player_member);
    header.push_back(b);
    std::snprintf(b, sizeof(b), "H slots=%d first_ground_slot=%d flights=%d empty_formations=%d areas=%d populated=%d",
                  t.count, t.first_ground, h.flights, empty_formations, n_areas, populated);
    header.push_back(b);
    const std::string text = format_manifest(header, v);
    const std::wstring dir = world_files_dir();
    if (dir.empty()) {
        LOG("world: no folder for the world files (the session has ended); no manifest");
        return;
    }
    const std::wstring path = numbered(dir, a.number, L".manifest.txt");
    if (!write_text(path, text, true)) {
        LOG("world: ERR could not write %ls (exists, or path too long)", path.c_str());
        return;
    }
    LOG("world: manifest %ls: %s; %zu lines, player %s, %d formations without members", path.c_str(),
        format_manifest_counts(v).c_str() + 2, v.size(), player_key.c_str(), empty_formations);
}

bool own_flight(int* index, int* members, int* member);  // the player flight, its size and our member (seat section)

// Host: the saved file and its final sidecar, packed, for clients that ask (T5).
void publish_mission(const Armed& a) {
    g_publish_ok = false;
    std::vector<uint8_t> msn, packed;
    uint32_t id = 0, raw = 0;
    if (!read_bytes(a.msn_path, &msn)) {
        LOG("world: ERR could not read %ls back to serve it", a.msn_path.c_str());
        return;
    }
    // The content list (what the mission uses, hashed), once per saved file: clients check it against their install.
    static std::wstring listed_path;
    static size_t listed_size = 0;
    static std::string listed;
    static std::vector<ContentEntry> listed_entries;
    static std::vector<std::string> listed_pool;
    static std::string listed_shared;
    if (a.msn_path != listed_path || msn.size() != listed_size || g_armed_shared != listed_shared) {
        listed_shared = g_armed_shared;
        listed_entries = mission_content(msn, g_host_shared.empty() ? nullptr : &g_host_shared);
        listed = format_content(listed_entries);
        listed_pool.clear();
        if (std::vector<ContentEntry> inv; gen_inventory(&inv, nullptr))
            for (const ContentEntry& e : inv)
                if (e.kind == 'G' && (g_host_shared.empty() || shared_has(g_host_shared.ground, e.name))) listed_pool.push_back(e.name);
        listed_path = a.msn_path;
        listed_size = msn.size();
    }
    if (!net::pack_mission(format_sidecar(a.sidecar) + listed + g_armed_shared, msn, &packed, &id, &raw)) {
        LOG("world: the mission is too big to serve (%zu bytes)", msn.size());
        return;
    }
    int flight = 0, members = 0, host_member = 0;
    own_flight(&flight, &members, &host_member);
    // Only the flights the lobby lists have seats: the host's seat, the summary and the seat checks use the same list.
    size_t left_out = 0;
    const std::vector<net::SeatFlight> friendly = net::friendly_flights(msn, &left_out);
    static size_t logged_left_out = 0;
    if (left_out && left_out != logged_left_out)
        LOG("world: %zu friendly flights sit in aircraft sections past the 64th (the seat number's limit); they have no seats and fly with the AI",
            left_out);
    logged_left_out = left_out;
    g_seat_flights = net::lobby_flights(friendly);
    static size_t logged_friendly = 0;
    if (friendly.size() != g_seat_flights.size() && friendly.size() != logged_friendly)
        LOG("world: the mission has %zu friendly flights; the lobby lists the first %zu, only they have seats",
            friendly.size(), g_seat_flights.size());
    logged_friendly = friendly.size();
    host_publish_mission(packed.data(), packed.size(), id, raw, flight, members, host_member, g_seat_flights);
    g_host_content = HostMissionContent{id, g_host_content.seq + 1, !g_host_shared.empty(), listed_entries, listed_pool};
    g_published_id = id;
    g_published_theatre = a.sidecar.theatre;
    g_published_clock = a.sidecar.hour * 3600 + a.sidecar.minute * 60 + a.sidecar.second;
    int seats = 0;
    for (const net::SeatFlight& f : g_seat_flights) seats += f.members < net::kSeatMembers ? f.members : net::kSeatMembers;
    // The lobby's summary of it (three short ASCII lines).
    char l1[40], l2[40], l3[40];
    const WorldSidecar& s = a.sidecar;
    std::snprintf(l1, sizeof(l1), "Theatre: %s", s.theatre.c_str());
    std::snprintf(l2, sizeof(l2), "%04d-%02d-%02d %02d:%02d, %s", s.year, s.month, s.day, s.hour, s.minute, s.aircraft.c_str());
    std::snprintf(l3, sizeof(l3), "%d seats in %zu friendly flights", seats, g_seat_flights.size());
    const char* const lines[3] = {l1, l2, l3};
    host_lobby_info(lines);
    g_world_host.store(true, std::memory_order_release);
    g_publish_ok = true;
    if (host_lobby_on()) route_host_published(id, msn);
}

void reset_world_end() {
    g_world_ended = false;
    g_end_drop_logged = g_end_ignored_logged = g_hand_fail_logged = false;
    g_hand_next_try = 0;
    g_hand_pending = false;
    g_hand_reason.clear();
    g_hand_kind = net::client_logic::HandBack::None;
}

StartPosition read_start_position(const void* msn, int option);

// Filled by h_Start after the mission's objects exist and only read until the next one; h_Start and every lookup run
// on the game's main thread.
PlacedKeys g_placed;

// The structures with a live object in the active areas, as remote_after_start walks them.
void key_base_objects(const void* msn) {
    const BYTE* areas = nullptr;
    int n_areas = 0;
    size_t moved = 0;
    if (!read_areas_head(msn, &areas, &n_areas)) {
        LOG("world: ERR the target areas are not as expected; base objects have no key");
        return;
    }
    for (int i = 0; i < n_areas; ++i) {
        AreaRaw ar{};
        if (!read_area(areas, i, &ar)) break;
        if (ar.active != 1) continue;
        for (int j = 0; j < ar.n_placed; ++j) {
            PlacedRaw p{};
            if (!read_placed(ar, j, &p)) continue;
            if (p.index != j) ++moved;
            if (p.obj && p.id != 0xffffffffu && p.index >= 0 && p.index <= 0xffff)
                g_placed.add(p.id, static_cast<uint16_t>(i), static_cast<uint16_t>(p.index));
        }
    }
    g_placed.seal();
    LOG("world: %zu base objects have a key", g_placed.size());
    // The game's damage call names a structure by its place in the area's list; the keys and the stream by its index.
    LOG("world: %s%zu structures have an index that differs from their place in the area's list",
        moved ? "WARNING " : "", moved);
}

int start_mission(void* msn) {
    if (g_join) reset_world_end();  // every flight, armed or not
    briefing_seat_restore("the flight starts");  // the host publishes the mission's own player flight
    base_wake_reset();
    radar_states_reset();
    gun_states_reset();
    flak_reset();
    weapons_ai_launches_reset();
    kill_log_reset();
    Armed a;
    AcquireSRWLockExclusive(&g_lock);
    if (g_mode == Mode::Off) {
        g_armed = Armed{};  // armed by a session that has ended since: the stock mission runs
    } else if (g_armed.on && g_armed.msn == msn) {
        a = g_armed;
        g_armed = Armed{};
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (!a.on) {
        LOG("world: a single mission starts without an armed world flow (Load page, or no New-page Accept); no "
            "manifest");
        return o_Start(msn);
    }
    Ctx c{};
    if (!resolve(&c, "mission start") || c.msn != msn) return o_Start(msn);
    if (g_join) {
        g_flying_id = g_load_path == a.msn_path ? g_fetched_id : 0;
    }
    const bool seeded = call_seed(c.rnd, a.seed);
    // -1 makes the start read the density through the getter, where it is recorded (Save) or forced (Load).
    const bool density_reset = write_density(c.sm, -1);
    g_force_density = g_mode == Mode::Load ? a.sidecar.density : -1;
    g_force_start = g_mode == Mode::Load ? a.sidecar.mission_start : -1;
    g_seen_density = g_seen_start = -1;
    LOG("world: mission start: RND seeded with %lu%s%s; %s", static_cast<unsigned long>(a.seed),
        seeded ? "" : " FAILED", density_reset ? "" : ", density reset FAILED",
        g_mode == Mode::Load ? "forcing the sidecar's density and mission start" : "recording density and start");
    g_spawn.rnd = o_Chance && o_PlacedSetup && o_HelpSetup && o_PlayerCalls ? static_cast<BYTE*>(c.rnd) : nullptr;
    g_spawn.msn = static_cast<const BYTE*>(msn);
    g_spawn.sm = reinterpret_cast<uintptr_t>(c.sm);
    g_spawn.seed = a.seed;
    g_spawn.log.clear();
    g_spawn.faults = 0;
    g_start_thread.store(GetCurrentThreadId(), std::memory_order_release);
    const int result = o_Start(msn);
    g_start_thread.store(0, std::memory_order_release);
    const bool keyed = g_spawn.rnd != nullptr;
    g_spawn.rnd = nullptr;
    int idx = -1, sd = -1;
    read_rnd(c.rnd, &idx, &sd);
    LOG("world: mission objects created (start returned %d): density %d (-1 = not read), RND seed %d index %d; mission start: %s",
        result, g_seen_density, sd, idx, format_start_position(read_start_position(msn, g_seen_start)).c_str());
    g_spawn_map = read_spawn_map(msn);
    g_spawn_draws = g_spawn.log.slot_draws();
    g_help_type = read_help_type(msn);
    const size_t spawned = static_cast<size_t>(std::count(g_spawn_map.begin(), g_spawn_map.end(), '1'));
    // The same line on every PC that flew this file: equal map hashes mean the same slots and help flight spawned.
    // The draws hash differs where some slot's creation drew more or less (the manifest's slot_draws line names it).
    LOG("world: spawn draws %s: %zu flight, %zu filler density, %zu ground, %zu help flight and %zu player calls "
        "decisions and %zu placed records keyed from seed %lu, %d faults; %zu of %zu slots spawned, help flight %s, "
        "map 0x%08lx, creation draws 0x%08lx",
        !keyed ? "NOT keyed (hooks missing)" : g_spawn.faults ? "PARTLY keyed (faults: some decisions unkeyed)" : "keyed",
        g_spawn.log.count(SpawnSite::Flight), g_spawn.log.count(SpawnSite::FillerDensity),
        g_spawn.log.count(SpawnSite::Ground), g_spawn.log.count(SpawnSite::HelpFlight),
        g_spawn.log.count(SpawnSite::PlayerCalls), g_spawn.log.placed(), static_cast<unsigned long>(a.seed),
        g_spawn.faults, spawned, g_spawn_map.size(), g_help_type.c_str(),
        static_cast<unsigned long>(spawn_map_hash(g_spawn_map + "|" + g_help_type)),
        static_cast<unsigned long>(spawn_map_hash(g_spawn_draws)));
    if (g_mode == Mode::Save) {
        a.sidecar.density = g_seen_density;
        a.sidecar.mission_start = g_seen_start;
        if (!write_text(a.sidecar_path, format_sidecar(a.sidecar), false))
            LOG("world: ERR could not rewrite %ls", a.sidecar_path.c_str());
        else
            LOG("world: sidecar %ls now holds density %d and mission start %d", a.sidecar_path.c_str(),
                g_seen_density, g_seen_start);
        publish_mission(a);
    }
    write_manifest(c, a, idx, sd);
    return result;
}

int __fastcall h_Start(void* msn) {
    DetourGuard guard;
    if (guard.closing()) return o_Start(msn);
    g_placed.clear();
    const int result = start_mission(msn);
    key_base_objects(msn);
    return result;
}

void remote_before_start();
void remote_after_start(void* msn);

// ---- seat (T3; any friendly flight, task 8) ----

struct StreamMasks {
    uint32_t awake = 0, asleep = 0, remote = 0;
};
bool read_stream_masks(StreamMasks m[2]);
bool set_flags(BYTE* obj, uint32_t set, uint32_t clear);
bool resolve_obj(const Om& o, uint32_t id, BYTE** obj, int* group_kind);

// Flight record fields (network-recon §10.1.1, recon-notes §31): flags, spawn chance, side mask, members.
constexpr size_t kFlightFlags = 0x77c, kFlightChance = 0x84, kFlightSide = 0x88;
constexpr size_t kFlightMemberArr = 0x938, kMemberBytes = 0x2d0, kMemberPilot = 0x128;
// The mission's second player id and the player member's pilot field, which the start sets with +0x1c.
constexpr size_t kOffPlayerObj2 = 0x20, kOffPlayerPilot = 0x34;
constexpr DWORD kRvaFriendlyMask = 0xb5cfc;  // SingleMission: the friendly side's mask (Save's Alignment rule)

struct PlayerFlight {
    int index = -1;    // +0x2b24, or the flight asked for
    int member = 0;    // +0x2b28
    int members = 0;   // flight record +0xe8
    int slot = -1;     // flight record +0x82
    uint32_t flags = 0, side = 0;
    int16_t chance = 0;
    BYTE* rec = nullptr;
};
// Flight `index` of the mission's list (bounded by its count). SEH only.
bool read_flight_at(const void* msn, int index, PlayerFlight* f) {
    __try {
        const BYTE* m = static_cast<const BYTE*>(msn);
        int count = 0;
        std::memcpy(&f->member, m + kOffPlayerMember, sizeof(int));
        std::memcpy(&count, m + kOffFlightCount, sizeof(int));
        f->index = index;
        if (count < 1 || count > kMaxSlots || index < 0 || index >= count) return false;
        const BYTE* node = *reinterpret_cast<const BYTE* const*>(m + kOffFlightHead);
        for (int i = 0; i < index && node; ++i) node = *reinterpret_cast<const BYTE* const*>(node + kFlightNodeNext);
        if (!node) return false;
        BYTE* rec = *reinterpret_cast<BYTE* const*>(node + kFlightNodeRec);
        if (!rec) return false;
        int16_t members = 0, slot = 0;
        std::memcpy(&members, rec + kFlightMembers, sizeof(members));
        std::memcpy(&slot, rec + kFlightSlot, sizeof(slot));
        std::memcpy(&f->flags, rec + kFlightFlags, sizeof(f->flags));
        std::memcpy(&f->side, rec + kFlightSide, sizeof(f->side));
        std::memcpy(&f->chance, rec + kFlightChance, sizeof(f->chance));
        f->members = members;
        f->slot = slot;
        f->rec = rec;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The player flight's record (+0x2b24). SEH only.
bool read_player_flight(const void* msn, PlayerFlight* f) {
    int index = -1;
    __try {
        std::memcpy(&index, static_cast<const BYTE*>(msn) + kOffPlayerFlight, sizeof(int));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return read_flight_at(msn, index, f);
}
/// <summary>After the start: the mode and time skip the game used, and where they left the player's flight.</summary>
StartPosition read_start_position(const void* msn, int option) {
    constexpr size_t kOffTimeSkip = 0x0c, kFlightStartTime = 0xb8;
    constexpr uint32_t kFlightOnGround = 0x400;
    StartPosition s;
    s.option = option;
    PlayerFlight f;
    const bool have_flight = read_player_flight(msn, &f);
    __try {
        const BYTE* m = static_cast<const BYTE*>(msn);
        std::memcpy(&s.mode, m + kOffStartMode, sizeof(s.mode));
        std::memcpy(&s.skip, m + kOffTimeSkip, sizeof(s.skip));
        if (have_flight) {
            std::memcpy(&s.take_off, f.rec + kFlightStartTime, sizeof(s.take_off));
            s.on_ground = (f.flags & kFlightOnGround) != 0;
            s.flight = f.index;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s.flight = -1;
    }
    return s;
}
int flight_count(const void* msn) {
    int count = 0;
    __try {
        std::memcpy(&count, static_cast<const BYTE*>(msn) + kOffFlightCount, sizeof(int));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return count < 0 ? 0 : count > kMaxSlots ? kMaxSlots : count;
}
uint32_t friendly_mask() {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    uint32_t m = 0;
    if (!sm || !is_expected_build(sm, kSmStamp, kSmSize, "SingleMission.dll")) return 0;
    __try {
        std::memcpy(&m, at_rva(sm, kRvaFriendlyMask), sizeof(m));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return m;
}
bool usable(const PlayerFlight& f, uint32_t friendly) {
    return seat_flight_usable(f.flags, f.side, friendly, f.members);
}

// A joined lobby pilot whose seat cannot be taken this flight. It must not fly the stock seat in the session: the host
// drives that pilot's avatar on the seat's aircraft, and the stock seat may be the host's jet, so two pilots would
// share one jet. Freeing the seat (kNoSeat) would not help: this PC would still fly the stock seat's aircraft, which
// another PC owns. So the pilot leaves the session for this flight (its Welcome is refused, or it says Bye if already
// welcomed), and the lobby shows why when it is back.
std::string g_seat_fail;          // why this flight's seat could not be taken (empty: taken, or not a lobby)
bool g_seat_fail_shown = true;    // the lobby has shown it
void seat_failed(const char* why) {
    if (!g_join || !g_lobby_hash || !g_seat_fail.empty()) return;
    std::string label = "seat " + std::to_string(g_seat);
    net::LobbyRosterMsg r{};
    uint32_t rtt = 0;
    if (g_fetch && g_fetch->roster(&r, &rtt) && g_fetched_flights_id == r.mission_id)
        label = net::seat_label(g_seat, g_fetched_flights.data(), g_fetched_flights.size());
    g_seat_fail = "Couldn't take seat " + label + ": " + why + ". You left the session for this flight.";
    g_seat_fail_shown = false;
    LOG("world: seat: ERR %s", g_seat_fail.c_str());
    if (client_welcomed()) client_leave_seat_failed();
}

// The seat bytes of the mission's friendly flights, as the lobby lists them (from the saved file there).
std::vector<int> mission_seats(const void* msn) {
    std::vector<int> out;
    const uint32_t friendly = friendly_mask();
    const int n = flight_count(msn);
    for (int i = 0; i < n && i < net::kSeatFlights; ++i) {
        PlayerFlight f{};
        if (!read_flight_at(msn, i, &f) || !usable(f, friendly)) continue;
        for (int m = 0; m < f.members && m < net::kSeatMembers; ++m)
            if (net::seat_of(i, m) >= 0) out.push_back(net::seat_of(i, m));
    }
    return out;
}

bool write_chance(BYTE* rec, int16_t v) {
    __try {
        std::memcpy(rec + kFlightChance, &v, sizeof(v));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Every PC of a shared world, before the start: a friendly flight with seats always spawns (its spawn chance becomes
// 100), so a seat in it exists whoever sits there. The rule reads the mission only, so every PC changes the same
// flights; the keyed draws are made as before.
void force_seat_flights(void* msn) {
    const uint32_t friendly = friendly_mask();
    if (!friendly) {
        LOG("world: seats: the friendly side mask could not be read; flights keep their spawn chances");
        return;
    }
    int flights = 0, forced = 0;
    char which[200] = {};
    size_t at = 0;
    const int n = flight_count(msn);
    for (int i = 0; i < n && i < net::kSeatFlights; ++i) {
        PlayerFlight f{};
        if (!read_flight_at(msn, i, &f) || !usable(f, friendly)) continue;
        ++flights;
        if (f.chance >= 100 || !write_chance(f.rec, 100)) continue;
        ++forced;
        if (at + 16 < sizeof(which)) {
            const int w = std::snprintf(which + at, sizeof(which) - at, "%s%d (%d%%)", forced > 1 ? ", " : "", i, f.chance);
            if (w > 0) at += static_cast<size_t>(w);
        }
    }
    LOG("world: seats: %d friendly flights hold seats; %d of them had a spawn chance below 100 and now spawn for sure%s%s",
        flights, forced, forced ? ": " : "", which);
}

bool own_flight(int* index, int* members, int* member) {
    PlayerFlight f{};
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    if (!sm || !read_player_flight(at_rva(sm, kRvaMsn), &f)) return false;
    *index = f.index;
    *members = f.members;
    *member = f.member;
    return true;
}

bool write_player_member(void* msn, int member) {
    __try {
        std::memcpy(static_cast<BYTE*>(msn) + kOffPlayerMember, &member, sizeof(int));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The object id of member m of mission slot s, and the player object (+0x1c). SEH only.
bool read_member_id(const SlotTable& t, int s, int m, uint32_t* id) {
    if (s < 0 || s >= t.count || m < 0 || m >= kMaxMembers) return false;
    __try {
        std::memcpy(id, t.arr + static_cast<size_t>(s) * kSlotBytes + kSlotMembers + 4 * static_cast<size_t>(m),
                    sizeof(uint32_t));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool read_player_obj(const void* msn, uint32_t* id) {
    __try {
        std::memcpy(id, static_cast<const BYTE*>(msn) + kOffPlayerObj, sizeof(uint32_t));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Before the start: how the player takes seat g_seat. A member of the player flight is written to +0x2b28 now (Load
// and Generate both reset it to 0, so this is the last moment; slot 32 then writes the pilot into that member). A
// member of another friendly flight is taken after the start (move_seat): the player flight (+0x2b24) drives the
// start's own player rules (its spawn chance, start position and time skip), so every PC starts with the same one.
// See lazy-sf2-recon: network-recon §10.2, recon-notes §31.
bool apply_seat(void* msn, SeatRoutePlan* plan) {
    PlayerFlight pf{};
    net::Seat s;
    if (!read_player_flight(msn, &pf)) {
        LOG("world: seat: refused (the player flight could not be read); stock seat");
        seat_failed("the mission's player flight could not be read");
        return false;
    }
    if (!net::seat_from_byte(net::seat_wire(g_seat), &s)) {
        LOG("world: seat: refused (seat %d is not a seat byte); stock seat", g_seat);
        seat_failed("it is not a seat");
        return false;
    }
    PlayerFlight tf{};
    bool have = true;
    if (s.flight == pf.index)
        tf = pf;
    else
        have = read_flight_at(msn, s.flight, &tf);
    *plan = plan_seat(s.flight, s.member, pf.index, pf.members, have ? tf.members : 0, have && usable(tf, friendly_mask()),
                      g_join);
    switch (plan->route) {
        case SeatRoute::Stock:
            LOG("world: seat: the player keeps member 0 of flight %d (the mission's own seat)", pf.index);
            return false;
        case SeatRoute::Refused:
            LOG("world: seat: refused (%s: seat %d is member %d of flight %d, %d members; the player flight is %d); "
                "stock seat", plan->why, g_seat, s.member, s.flight, have ? tf.members : 0, pf.index);
            seat_failed(plan->why);
            return false;
        case SeatRoute::Move:
            LOG("world: seat: the player takes member %d of flight %d (%d members) after the start; the start keeps "
                "flight %d as the player flight", s.member, s.flight, tf.members, pf.index);
            return true;
        case SeatRoute::Member:
            break;
    }
    if (!write_player_member(msn, s.member)) {
        LOG("world: ERR seat: writing the member index faulted; stock seat");
        seat_failed("the mission could not be written");
        return false;
    }
    LOG("world: seat: the player takes member %d (x-%d) of flight %d (%d members) instead of member %d", s.member,
        s.member + 1, pf.index, pf.members, pf.member);
    return true;
}

// Writes the player's seat fields as the start sets them. SEH only.
bool write_player_seat(void* msn, const PlayerFlight& tf, int flight, int member, uint32_t id) {
    __try {
        int32_t pilot = 0;
        std::memcpy(&pilot, tf.rec + kFlightMemberArr + static_cast<size_t>(member) * kMemberBytes + kMemberPilot, 4);
        BYTE* m = static_cast<BYTE*>(msn);
        std::memcpy(m + kOffPlayerFlight, &flight, sizeof(int));
        std::memcpy(m + kOffPlayerMember, &member, sizeof(int));
        std::memcpy(m + kOffPlayerObj, &id, sizeof(id));
        std::memcpy(m + kOffPlayerObj2, &id, sizeof(id));
        std::memcpy(m + kOffPlayerPilot, &pilot, sizeof(pilot));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// After the start, before FlightEngine makes the mission's player object the player (it reads +0x1c next): the
// player moves to the seat's aircraft, as the start would have put it there (+0x2b24/+0x2b28, +0x1c/+0x20, the
// member's pilot field, and awake). SetPlayer then loads its cockpit and avionics as for any player aircraft.
// The pilot value slot 32 writes into the player member before the start (record +0xa76) is not moved: the start has
// built the aircraft from the record already, so a copy now would reach only the record, and the seat's aircraft was
// built from its flight's own value, the same on every PC.
void move_seat(void* msn, const SeatRoutePlan& p) {
    PlayerFlight tf{};
    SlotTable t{};
    SlotRaw sr{};
    uint32_t id = 0xffffffffu;
    const bool read = read_flight_at(msn, p.flight, &tf) && read_slot_table(msn, &t) && tf.slot >= 0 &&
                      tf.slot < t.count && read_slot(t, tf.slot, &sr);
    if (read) read_member_id(t, tf.slot, p.member, &id);
    const SeatMoveWrite w = plan_move(p, read ? tf.slot : -1, read ? sr.members : 0, id);
    if (!w.ok) {
        LOG("world: ERR seat: member %d of flight %d (slot %d): %s after the start; the player keeps the player "
            "flight's seat", p.member, p.flight, tf.slot, w.why);
        seat_failed(w.why);
        return;
    }
    if (!write_player_seat(msn, tf, w.flight, w.member, w.id)) {
        LOG("world: ERR seat: moving the player to member %d of flight %d faulted", p.member, p.flight);
        seat_failed("the mission could not be written");
        return;
    }
    // A later flight is built asleep (its formation wakes it at its start time): the player's aircraft is awake now.
    HMODULE omm = GetModuleHandleW(L"ObjectManager.dll");
    Om om;
    BYTE* obj = nullptr;
    int group = 0;
    StreamMasks mk[2];
    const bool woke = omm && read_om(omm, &om) && resolve_obj(om, id, &obj, &group) && group == 1 && read_stream_masks(mk) &&
                      set_flags(obj, mk[0].awake, mk[0].asleep);
    LOG("world: seat: the player is member %d of flight %d (slot %d, aircraft 0x%08lx)%s", p.member, p.flight, tf.slot,
        static_cast<unsigned long>(id), woke ? "" : "; ERR it could not be woken");
}

void check_seat(void* msn) {
    PlayerFlight f{};
    SlotTable t{};
    uint32_t member_id = 0, player_id = 0;
    if (!read_player_flight(msn, &f) || !read_slot_table(msn, &t) || !read_member_id(t, f.slot, f.member, &member_id) ||
        !read_player_obj(msn, &player_id)) {
        LOG("world: seat check: the mission could not be read after the start");
        return;
    }
    const bool ok = player_id == member_id && net::seat_of(f.index, f.member) == g_seat;
    LOG("world: seat check: flight %d member %d (seat %d), player object 0x%08lx, member %d of slot %d is 0x%08lx: %s",
        f.index, f.member, net::seat_of(f.index, f.member), static_cast<unsigned long>(player_id), f.member, f.slot,
        static_cast<unsigned long>(member_id), ok ? "ok" : "MISMATCH");
    if (!ok) {
        seat_failed("the mission's player is not the seat's aircraft after the start");
        return;
    }
    // The tracker took the first aircraft built (member 0) as the player; every feature that follows the player (our
    // State, the avatar choice, the seat takeover) must use the member we fly.
    void* obj = world_player_object();
    wchar_t name[64] = {};
    if (obj && track_set_player(obj, name, 64)) {
        sim_player_retarget();
        LOG("world: seat: the aircraft tracker takes member %d of flight %d (%p \"%ls\") as the player", f.member,
            f.index, obj, name);
    } else {
        LOG("world: ERR seat: member %d's aircraft (%p) is not tracked; the tracker keeps the first aircraft built as "
            "the player", f.member, obj);
        // Our State, avatar and remote marking would then follow the first aircraft built (another PC's jet).
        seat_failed("its aircraft is not tracked as the player");
    }
}

void* g_remote_deferred = nullptr;  // the MSN whose mark pass waits for the host's session (game thread)

void* seat_object(int seat);
// Hosting a lobby, after the start: every seat a pilot holds is awake on the host (a later flight is built asleep), so
// a client's avatar flies from the start; the stream's awake event wakes it on the other PCs.
void wake_held_seats(void* msn) {
    const std::vector<int> held = host_lobby_held_seats();
    if (held.empty()) return;
    StreamMasks mk[2];
    if (!read_stream_masks(mk)) {
        LOG("world: seats: ERR the flag masks could not be read; held seats are not woken");
        return;
    }
    PlayerFlight pf{};
    const int anchor = read_player_flight(msn, &pf) ? pf.index : -1;
    int woken = 0, missing = 0;
    for (const int seat : held) {
        if (seat / net::kSeatMembers == anchor) continue;  // the player flight starts awake
        BYTE* obj = static_cast<BYTE*>(seat_object(seat));
        if (obj && set_flags(obj, mk[0].awake, mk[0].asleep))
            ++woken;
        else
            ++missing;
    }
    if (woken || missing)
        LOG("world: seats: %d held seats in other flights woken at the start%s", woken,
            missing ? " (some have no aircraft)" : "");
}

// Hosting a lobby: the seat the host flies is the book's among this mission's seats, taken as the flight starts.
void host_lobby_seat(void* msn) {
    if (g_join || g_seat_from_env) return;
    // The book's own seats (the published file's flights); the mission's when nothing is published yet.
    std::vector<int> seats;
    for (const uint8_t b : net::flight_seats(g_seat_flights)) seats.push_back(b);
    if (seats.empty()) seats = mission_seats(msn);
    const int s = host_lobby_seat_in(seats);
    if (s == -2) return;
    LOG("world: the lobby gives the host seat %d (flight %d, member %d)%s", s, s < 0 ? -1 : s / net::kSeatMembers,
        s < 0 ? -1 : s % net::kSeatMembers, s == g_seat ? "" : " (changed)");
    g_seat = s;
}

int __fastcall h_Slot32(void* msn) {
    DetourGuard guard;
    if (guard.closing()) return o_Slot32(msn);
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    const bool ours = sm && msn == at_rva(sm, kRvaMsn);
    if (ours) briefing_seat_restore("the flight starts");  // the start's player rules read the mission's own player flight
    // A shared world or its replay: every PC (and a LAZYSF2_WORLD_LOAD run of its file) builds the same one.
    const bool world = g_mode != Mode::Off || g_join;
    if (ours && g_mode == Mode::Save) host_lobby_seat(msn);
    if (!ours || (g_seat < 0 && !g_remote && !world)) return o_Slot32(msn);
    g_seat_fail.clear();  // a new flight
    if (world) force_seat_flights(msn);
    if (g_remote) remote_before_start();
    SeatRoutePlan plan{};
    if (g_join && g_lobby_hash && !g_seat_from_env) {
        apply_lobby_seat();  // the book's latest word on our seat
        if (g_seat < 0) seat_failed("you have no seat in the host's mission");
    }
    const bool seated = g_seat >= 0 && apply_seat(msn, &plan);
    const int r = o_Slot32(msn);
    if (seated && plan.route == SeatRoute::Move) move_seat(msn, plan);
    if (seated) check_seat(msn);
    if (g_mode == Mode::Save) wake_held_seats(msn);
    if (g_remote) {
        if (g_join && !client_welcomed()) {
            // We loaded first: our world stays local (we own it) until the host's session; then it is offered to the
            // host and marked remote (handover task 4).
            g_remote_deferred = msn;
            LOG("world: remote: we loaded the mission before the host's session: our AI runs the world until then");
        } else {
            remote_after_start(msn);
        }
    }
    return r;
}

// ---- mass remote and the damage block (T4) ----

// AircraftObject's and GroundObject's REMOTEOBJECT masks (the object manager hands out one bit per flag name, so
// vehicles and ships in the GroundObject group use the same bit). See lazy-sf2-recon: network-recon §10.4 and §10.13.
constexpr DWORD kAoStamp = 0x51d220bd, kAoSize = 0xc2000, kRvaAoRemoteMask = 0xb7b28;
constexpr DWORD kGoStamp = 0x51d220a7, kGoSize = 0x54000, kRvaGoRemoteMask = 0x4d620;
constexpr DWORD kGmStamp = 0x51d220a2, kGmSize = 0x47000;
constexpr DWORD kNvStamp = 0x51d220cd, kNvSize = 0x4a000;
constexpr size_t kDamageIface = 0x1c;  // QI 9, the damage interface, inside every aircraft and ground object

std::atomic<bool> g_remote_on{false};          // set after the marking pass, cleared at the next start
std::atomic<uint32_t> g_mask_air{0}, g_mask_ground{0};
std::atomic<uint64_t> g_blocked{0};
HMODULE g_ao = nullptr, g_ao_bad = nullptr, g_go = nullptr, g_go_bad = nullptr, g_gm = nullptr, g_gm_bad = nullptr,
        g_nv = nullptr, g_nv_bad = nullptr, g_cm = nullptr, g_cm_bad = nullptr;  // guarded by g_hook_lock

bool read_mask(const wchar_t* module, DWORD stamp, DWORD size, const char* name, DWORD rva, uint32_t* out) {
    HMODULE m = GetModuleHandleW(module);
    if (!m || !is_expected_build(m, stamp, size, name)) return false;
    __try {
        std::memcpy(out, at_rva(m, rva), sizeof(uint32_t));
        return *out != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The object an id names, and which group it is in. SEH only.
bool resolve_obj(const Om& o, uint32_t id, BYTE** obj, int* group_kind) {
    __try {
        if (id == 0xffffffffu || !o.mgr) return false;
        const uint32_t ngroups = *reinterpret_cast<const uint32_t*>(o.mgr + kMgrGroupCount);
        const uintptr_t arr = *reinterpret_cast<const uintptr_t*>(o.mgr + kMgrGroups);
        const uint32_t gi = id >> 24, slot = id & 0xffffff;
        if (!arr || gi >= ngroups || gi >= kMaxGroups) return false;
        const uintptr_t grp = arr + gi * kGroupStride;
        const uint32_t count = *reinterpret_cast<const uint32_t*>(grp + kGrpCount);
        const uintptr_t* slots = *reinterpret_cast<const uintptr_t* const*>(grp + kGrpSlots);
        if (!slots || slot >= count || slot >= kMaxGroupSlots) return false;
        *obj = reinterpret_cast<BYTE*>(slots[slot]);
        *group_kind = grp == o.aircraft_grp ? 1 : grp == o.ground_grp ? 2 : grp == o.gformation_grp ? 3 : 0;
        return *obj != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// 0 set now, 1 already set, 2 faulted.
int set_flag(BYTE* obj, uint32_t mask) {
    __try {
        uint32_t f = 0;
        std::memcpy(&f, obj + kObjFlags, sizeof(f));
        if (f & mask) return 1;
        f |= mask;
        std::memcpy(obj + kObjFlags, &f, sizeof(f));
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

// The player's aircraft by its flag (+0x168 bit 1), besides the mission's player id. SEH only.
bool has_player_flag(const BYTE* obj) {
    __try {
        uint32_t f = 0;
        std::memcpy(&f, obj + 0x168, 4);
        return (f & 1u) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void mark_one(const Om& om, uint32_t id, uint32_t player, RemoteKind kind, RemoteCounts* c) {
    BYTE* obj = nullptr;
    int group = 0;
    const bool resolved = resolve_obj(om, id, &obj, &group);
    // Never the player's jet: by the mission's player id, the aircraft tracker's player, or its player flag.
    if (resolved && (id == player || (group == 1 && (obj == sim_player_object() || has_player_flag(obj))))) {
        if (id != player)
            LOG("world: remote: aircraft 0x%08lx (%p) left local as a player (%s) though the mission's player is "
                "0x%08lx", static_cast<unsigned long>(id), obj,
                obj == sim_player_object() ? "the aircraft tracker's player" : "its player flag",
                static_cast<unsigned long>(player));
        ++c->player;
        return;
    }
    if (!should_mark_remote(id, player, resolved) || group == 0) {
        ++c->unresolved;
        return;
    }
    const uint32_t mask = group == 1 ? g_mask_air.load() : g_mask_ground.load();
    const int r = set_flag(obj, mask);
    if (r == 0) c->count(kind);
    else if (r == 1) ++c->already;
    else ++c->faulted;
}

void remote_before_start() {
    g_remote_deferred = nullptr;
    const bool was = g_remote_on.exchange(false);
    const uint64_t n = g_blocked.exchange(0);
    if (was) LOG("world: remote: the last mission blocked %llu local damage calls to remote objects", n);
}

// After the start: every object of the mission except the player's is made REMOTEOBJECT, and from now on local
// damage to REMOTEOBJECT objects is dropped (with NET null the game would apply it; network-recon §10.4).
void remote_after_start(void* msn) {
    uint32_t air = 0, ground = 0;
    if (!read_mask(L"AircraftObject.dll", kAoStamp, kAoSize, "AircraftObject.dll", kRvaAoRemoteMask, &air) ||
        !read_mask(L"GroundObject.dll", kGoStamp, kGoSize, "GroundObject.dll", kRvaGoRemoteMask, &ground)) {
        LOG("world: remote: refused (REMOTEOBJECT masks unreadable or not set)");
        return;
    }
    if (air != ground) LOG("world: remote: note the aircraft and ground REMOTEOBJECT masks differ (0x%08lx, 0x%08lx)",
                           static_cast<unsigned long>(air), static_cast<unsigned long>(ground));
    g_mask_air = air;
    g_mask_ground = ground;
    Om om;
    HMODULE omm = GetModuleHandleW(L"ObjectManager.dll");
    SlotTable t{};
    uint32_t player = 0xffffffffu;
    if (!omm || !is_expected_build(omm, kOmStamp, kOmSize, "ObjectManager.dll") || !read_om(omm, &om) ||
        !read_slot_table(msn, &t) || !read_player_obj(msn, &player)) {
        LOG("world: remote: refused (object manager or slot table not as expected)");
        return;
    }
    RemoteCounts c;
    for (int i = 0; i < t.count; ++i) {
        SlotRaw s{};
        if (!read_slot(t, i, &s)) break;
        if (s.formation == 0xffffffffu) continue;
        for (int m = 0; m < s.members; ++m)
            mark_one(om, s.ids[m], player, i < t.first_ground ? RemoteKind::Aircraft : RemoteKind::Ground, &c);
    }
    const BYTE* areas = nullptr;
    int n_areas = 0;
    if (read_areas_head(msn, &areas, &n_areas)) {
        for (int i = 0; i < n_areas; ++i) {
            AreaRaw ar{};
            if (!read_area(areas, i, &ar)) break;
            if (ar.active != 1) continue;
            for (int j = 0; j < ar.n_placed; ++j) {
                PlacedRaw p{};
                if (read_placed(ar, j, &p) && p.obj && p.id != 0xffffffffu)
                    mark_one(om, p.id, player, RemoteKind::Placed, &c);
            }
        }
    }
    g_remote_on = true;
    LOG("world: remote: %s (mask 0x%08lx); local damage to REMOTEOBJECT objects is now blocked",
        format_remote_counts(c).c_str(), static_cast<unsigned long>(air));
}

// Damage interface slots 4 (kinetic, 5 args), 5 (directed, 8) and 6 (blast, 6), per class DLL; the shooter id is the
// fourth argument in each. Index: class * 3 + (slot - 4); classes aircraft, ground, vehicle, ship, cruise missile.
constexpr int kDmgCruise = 12;  // the first index of the last class
void* g_dmg_orig[kDmgCruise + 3] = {};
const char* const kDmgClass[4] = {"aircraft", "ground object", "vehicle", "ship"};

// args are the call's arguments (5, 8 or 6 of them); the shooter id is args[3]. A hit the hit claims take (a
// claim sent for a remote target, or a hit forwarded to the PC that owns the target) is dropped here too.
bool damage_blocked(void* iface, int k, const uint32_t* args) {
    const uint32_t shooter = args[3];
    BYTE* obj = static_cast<BYTE*>(iface) - kDamageIface;
    if (k >= kDmgCruise) return missile_end_ignores_hit(obj);
    bool remote = false;
    if (g_remote_on.load(std::memory_order_acquire)) {
        const uint32_t mask =
            k < 3 ? g_mask_air.load(std::memory_order_relaxed) : g_mask_ground.load(std::memory_order_relaxed);
        uint32_t flags = 0;
        __try {
            std::memcpy(&flags, obj + kObjFlags, sizeof(flags));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        remote = block_damage(true, flags, mask);
    }
    const bool taken = hits_on_damage(obj, 4 + k % 3, args, remote);
    if (!remote) return taken;
    const uint64_t n = g_blocked.fetch_add(1) + 1;
    if (log_milestone(n))
        LOG("world: remote: blocked %s damage (slot %d) to %s %p from shooter 0x%08lx (%llu blocked so far)",
            k % 3 == 0 ? "kinetic" : k % 3 == 1 ? "directed" : "blast", 4 + k % 3, kDmgClass[k / 3], obj,
            static_cast<unsigned long>(shooter), n);
    return true;
}

using Dmg5_t = int(__fastcall*)(void*, void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
using Dmg8_t = int(__fastcall*)(void*, void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                uint32_t);
using Dmg6_t = int(__fastcall*)(void*, void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);

// The originals are void; eax is passed through anyway. A blocked call returns 0 and pops the same arguments.
template <int K>
int __fastcall h_dmg5(void* i, void* e, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t f) {
    DetourGuard guard;
    if (guard.closing()) return reinterpret_cast<Dmg5_t>(g_dmg_orig[K])(i, e, a, b, c, d, f);
    const uint32_t args[5] = {a, b, c, d, f};
    if (damage_blocked(i, K, args)) return 0;
    return reinterpret_cast<Dmg5_t>(g_dmg_orig[K])(i, e, a, b, c, d, f);
}
template <int K>
int __fastcall h_dmg8(void* i, void* e, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t f, uint32_t g,
                      uint32_t h, uint32_t j) {
    DetourGuard guard;
    if (guard.closing()) return reinterpret_cast<Dmg8_t>(g_dmg_orig[K])(i, e, a, b, c, d, f, g, h, j);
    c = missile_blast_radius2(static_cast<BYTE*>(i) - kDamageIface, d, f, c);  // before a forward takes the args
    const uint32_t args[8] = {a, b, c, d, f, g, h, j};
    if (damage_blocked(i, K, args)) return 0;
    return reinterpret_cast<Dmg8_t>(g_dmg_orig[K])(i, e, a, b, c, d, f, g, h, j);
}
template <int K>
int __fastcall h_dmg6(void* i, void* e, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t f, uint32_t g) {
    DetourGuard guard;
    if (guard.closing()) return reinterpret_cast<Dmg6_t>(g_dmg_orig[K])(i, e, a, b, c, d, f, g);
    c = missile_blast_radius2(static_cast<BYTE*>(i) - kDamageIface, d, f, c);  // before a forward takes the args
    const uint32_t args[6] = {a, b, c, d, f, g};
    if (damage_blocked(i, K, args)) return 0;
    return reinterpret_cast<Dmg6_t>(g_dmg_orig[K])(i, e, a, b, c, d, f, g);
}

// CruiseMissileObject's damage interface slot 2 (the damage level): a guided missile that hits its target calls it, also
// one that does no damage here. See lazy-sf2-recon: kb/missile-flight.md section 10.
using CruiseLevel_t = int(__fastcall*)(void*, void*, int);
CruiseLevel_t o_CruiseLevel = nullptr;
int __fastcall h_CruiseLevel(void* i, void* e, int level) {
    DetourGuard guard;
    if (!guard.closing() && level && missile_end_ignores_hit(static_cast<BYTE*>(i) - kDamageIface)) return 0;
    return o_CruiseLevel(i, e, level);
}

bool read_flags(const BYTE* obj, uint32_t* f) {
    __try {
        std::memcpy(f, obj + kObjFlags, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- the world stream (T6) ----

// Flag masks for wake-ups (AircraftObject +0x63e70 and GroundObject +0x16ee0 ask the object manager for them by name).
constexpr DWORD kRvaAoAwakeMask = 0xb7b14, kRvaAoAsleepMask = 0xb7b18;
constexpr DWORD kRvaGmVtable = 0x347a4, kRvaNvVtable = 0x375f4;  // vehicles and ships move; static sites do not
constexpr DWORD kRvaAoDestroy = 0x41030, kRvaGoDestroy = 0x159b0;  // primary slot 29 in AircraftObject / GroundObject
constexpr size_t kSlotDestroy = 29;
constexpr size_t kObjVel = 0x50, kObjRates = 0xd0, kObjMatrix = 0xdc, kObjDamage = 0x16c, kPlacedDamage = 0x04;
constexpr int kDestroyedLevel = 5;
constexpr double kEventEvery = 1.0;  // seconds of host time between event walks

// AircraftFormation: each flight's formation object holds its AI at +0x24 (AircraftFormationAIClass, vtable +0x171ac),
// whose current waypoint is +0x18 (count +0x14); slot 10 (+0x7d00, thiscall(int), ret 4) sets it, clamped, and slot 11
// reads it. See lazy-sf2-recon: network-recon §10.17.
constexpr DWORD kAfStamp = 0x51d22040, kAfSize = 0x23000;
constexpr DWORD kRvaAfAiVtable = 0x171ac, kRvaAfSetWaypoint = 0x7d00;
constexpr size_t kFormationAi = 0x24, kAiWaypoint = 0x18, kAiWaypointCount = 0x14, kAiSetWaypointSlot = 10;

// The formation AI of a flight's formation object, if it is what we expect. SEH only.
BYTE* formation_ai(const BYTE* formation, uintptr_t af) {
    if (!formation || !af) return nullptr;
    __try {
        BYTE* ai = *reinterpret_cast<BYTE* const*>(formation + kFormationAi);
        if (!ai || *reinterpret_cast<const uintptr_t*>(ai) != af + kRvaAfAiVtable) return nullptr;
        return ai;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
bool read_waypoint(const BYTE* ai, int* wp, int* count) {
    __try {
        std::memcpy(wp, ai + kAiWaypoint, 4);
        std::memcpy(count, ai + kAiWaypointCount, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// Sets the flight's current waypoint through the AI's own slot 10 (it clamps and recomputes its leg). 0 ok, 2 faulted,
// 1 the slot is not the function we read.
int set_waypoint(BYTE* ai, uintptr_t af, int wp) {
    uintptr_t fn = 0;
    __try {
        fn = reinterpret_cast<uintptr_t>((*reinterpret_cast<void***>(ai))[kAiSetWaypointSlot]);
        if (fn != af + kRvaAfSetWaypoint) return 1;
        reinterpret_cast<void(__fastcall*)(void*, void*, int)>(fn)(ai, nullptr, wp);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

struct ObjFull {
    BYTE* obj = nullptr;
    int group = 0;  // 1 aircraft, 2 ground group
    bool mover = false;
    uint32_t flags = 0;
    int level = 0;
    net::ObjPose pose{};
};

// Reads what the stream needs from one object. SEH only.
bool read_full(const Om& om, uint32_t id, uintptr_t gm, uintptr_t nv, ObjFull* f) {
    if (!resolve_obj(om, id, &f->obj, &f->group) || f->group == 0) return false;
    __try {
        const BYTE* o = f->obj;
        std::memcpy(&f->flags, o + kObjFlags, 4);
        std::memcpy(&f->level, o + kObjDamage, 4);
        std::memcpy(f->pose.pos, o + kObjPos, sizeof(f->pose.pos));
        std::memcpy(f->pose.ang, o + kObjAngles, sizeof(f->pose.ang));
        if (f->group == 1) {
            f->mover = true;
            std::memcpy(f->pose.vel, o + kObjVel, sizeof(f->pose.vel));
            std::memcpy(f->pose.rates, o + kObjRates, sizeof(f->pose.rates));
        } else {
            // Vehicles and ships: position and angles only; their velocity field is not known yet (network-recon §10.4).
            const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(o);
            f->mover = (gm && vt == gm + kRvaGmVtable) || (nv && vt == nv + kRvaNvVtable);
            f->pose.vel[0] = f->pose.vel[1] = f->pose.vel[2] = 0;
            f->pose.rates[0] = f->pose.rates[1] = f->pose.rates[2] = 0;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool read_i16(const void* p, int16_t* v) {
    __try {
        std::memcpy(v, p, 2);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

constexpr DWORD kRvaGoAwakeMask = 0x4d60c, kRvaGoAsleepMask = 0x4d610;
// The flag masks per class: [0] aircraft (AircraftObject), [1] the GroundObject group (GroundObject's; vehicles and
// ships get the same bits from the object manager by name, which the caller checks once).
bool read_stream_masks(StreamMasks m[2]) {
    return read_mask(L"AircraftObject.dll", kAoStamp, kAoSize, "AircraftObject.dll", kRvaAoAwakeMask, &m[0].awake) &&
           read_mask(L"AircraftObject.dll", kAoStamp, kAoSize, "AircraftObject.dll", kRvaAoAsleepMask, &m[0].asleep) &&
           read_mask(L"AircraftObject.dll", kAoStamp, kAoSize, "AircraftObject.dll", kRvaAoRemoteMask, &m[0].remote) &&
           read_mask(L"GroundObject.dll", kGoStamp, kGoSize, "GroundObject.dll", kRvaGoAwakeMask, &m[1].awake) &&
           read_mask(L"GroundObject.dll", kGoStamp, kGoSize, "GroundObject.dll", kRvaGoAsleepMask, &m[1].asleep) &&
           read_mask(L"GroundObject.dll", kGoStamp, kGoSize, "GroundObject.dll", kRvaGoRemoteMask, &m[1].remote);
}

uintptr_t module_if(const wchar_t* name, DWORD stamp, DWORD size, const char* label) {
    HMODULE m = GetModuleHandleW(name);
    return m && is_expected_build(m, stamp, size, label) ? reinterpret_cast<uintptr_t>(m) : 0;
}

// The aircraft in a seat (a peer's seat, as the host assigned it: member of a flight). Game thread.
void* seat_object(int seat) {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    HMODULE omm = GetModuleHandleW(L"ObjectManager.dll");
    net::Seat st;
    if (!sm || !omm || seat < 0 || !net::seat_from_byte(net::seat_wire(seat), &st)) return nullptr;
    void* msn = at_rva(sm, kRvaMsn);
    PlayerFlight f{};
    SlotTable t{};
    uint32_t id = 0;
    Om om;
    BYTE* obj = nullptr;
    int group = 0;
    if (!read_flight_at(msn, st.flight, &f) || st.member >= f.members || !read_slot_table(msn, &t) ||
        !read_member_id(t, f.slot, st.member, &id) || !read_om(omm, &om) || !resolve_obj(om, id, &obj, &group) ||
        group != 1)
        return nullptr;
    return obj;
}

// The key table's slots, built the same way on every PC once the mission's objects exist: every slot record in the
// mission's slot order, its member count (0 when its spawn draw failed) and the hash of its members' type names in
// member order. See lazy-sf2-recon: recon-notes §30.
std::vector<net::WorldKeySlot> key_slots(const SlotTable& t, const Om& om) {
    std::vector<net::WorldKeySlot> out;
    out.reserve(static_cast<size_t>(t.count));
    for (int i = 0; i < t.count; ++i) {
        SlotRaw s{};
        if (!read_slot(t, i, &s)) break;
        net::WorldKeySlot k{static_cast<uint16_t>(i), 0, 0};
        if (s.formation != 0xffffffffu && s.members > 0) {
            k.members = static_cast<uint8_t>(s.members);
            for (int m = 0; m < s.members; ++m) {
                ObjRaw r{};
                k.hash = net::world_type_hash(k.hash, read_object(om, s.ids[m], &r) ? r.type : "?");
            }
        }
        out.push_back(k);
    }
    return out;
}

// The key table in parts, from part *from (0 if null); false if a part could not be queued, and *from is then that
// part, so a retry sends only what no client took yet (a client that missed a reliable part has been let go).
template <class Send>
bool send_key_table(uint32_t mission, uint8_t table, const net::WorldKeyTable& keys, Send&& send,
                    size_t* from = nullptr) {
    const std::vector<net::WorldKeySlot>& s = keys.slots();
    const size_t parts = (s.size() + net::kKeySlotsPerPart - 1) / net::kKeySlotsPerPart;
    if (parts == 0 || parts > net::kKeyTableMaxParts) return false;
    uint8_t buf[net::kWorldMaxMessage];
    for (size_t p = from ? *from : 0; p < parts; ++p) {
        const size_t first = p * net::kKeySlotsPerPart, n = (std::min)(net::kKeySlotsPerPart, s.size() - first);
        const size_t len = net::encode_key_table_part(mission, table, static_cast<uint8_t>(p), static_cast<uint8_t>(parts),
                                                      s.data() + first, n, buf, sizeof(buf));
        if (!len || !send(buf, len)) {
            if (from) *from = p;
            return false;
        }
    }
    if (from) *from = parts;
    return true;
}

struct HostStream {
    const void* msn = nullptr;
    const BYTE* slots = nullptr;  // the slot array of the mission being streamed: a new one starts over
    uint32_t epoch = 0, mission = 0;  // sim_player_epoch() and the published mission it was reset for
    bool have_masks = false;      // read once per reset (the build checks are not repeated every frame)
    StreamMasks masks[2];
    uintptr_t gm = 0, nv = 0, af = 0;
    net::WorldSendClock clock;
    net::WorldKeyTable keys;
    uint8_t table = 0;  // the key table's id: a new one with every reset
    int parked = 0, moving = 0;  // at the last walk
    net::WorldCatchUp catchup;   // joiners still getting every object's state once
    bool table_pending = false, logged_table_fail = false;  // the reset's broadcast of the key table is still owed
    size_t table_part = 0;  // ... from this part on
    net::WorldEventTracker tracker;
    uint32_t seq = 0, eseq = 0;
    double next_events = 0, next_report = 0, next_waypoints = 0;
    uint64_t states = 0, state_bytes = 0, events = 0, msgs = 0, send_fail = 0;
    bool logged_start = false;
};
HostStream* g_hs = nullptr;  // game thread


}  // namespace

bool host_mission_lacks(uint32_t mission_id, HostMissionReport* out) {
    if (!mission_id || g_host_content.id != mission_id) return false;
    static hooks::HostCheckCache checked;  // by pilot tag: callsigns are not unique
    const uint32_t seq = g_host_content.seq;
    std::vector<net::HostCore::LobbyPilotInventory> pilots;
    const auto want = [&](uint32_t tag, uint32_t version) { return !checked.fresh(tag, seq, version); };
    if (!host_lobby_pilots(&pilots, want)) return false;
    std::vector<uint32_t> tags;
    for (const auto& p : pilots) tags.push_back(p.tag);
    checked.prune(tags);  // a pilot that has left logs again when it returns
    out->pilots = pilots.size();
    for (const auto& p : pilots) {
        if (!p.complete) {
            out->waiting.push_back(p.callsign);
            continue;
        }
        if (!checked.fresh(p.tag, seq, p.version)) {
            if (p.e.empty()) {  // not copied: never check an inventory that is not there
                out->waiting.push_back(p.callsign);
                continue;
            }
            std::vector<ContentEntry> inv;
            inv.reserve(p.e.size());
            for (const auto& w : p.e) inv.push_back({static_cast<char>(w.kind), w.name, w.hash});
            const std::string diff =
                host_check_pilot(g_host_content.entries, g_host_content.pool, inv, g_host_content.pool_is_shared);
            if (checked.store(p.tag, seq, p.version, diff)) {
                if (diff.empty())
                    LOG("lobby: %s has what the mission uses (aircraft and ground objects from their inventory; the theatre "
                        "and weapons are not checked by the host)",
                        p.callsign.c_str());
                else
                    LOG("lobby: %s cannot fly this mission: %s (ground objects compared by type names; the theatre and "
                        "weapons are not checked by the host)",
                        p.callsign.c_str(), diff.c_str());
            }
        }
        if (const std::string* d = checked.diff(p.tag); d && !d->empty()) out->lacks.push_back({p.callsign, *d});
    }
    return true;
}


bool world_host_streaming() { return g_world_host.load(std::memory_order_acquire); }

void* world_member_object(int seat) {
    if ((!g_world_host.load(std::memory_order_acquire) && !g_join) || seat < 0 || seat == net::kNoSeat) return nullptr;
    return seat_object(seat);
}

bool world_host_snapshot(int slot, uint32_t mission_id, WorldSendToFn send) {
    if (!g_world_host.load(std::memory_order_acquire) || !send) return true;
    std::vector<net::WorldEventRec> ev;
    if (g_hs && g_hs->mission == g_published_id && g_hs->keys.size()) {
        const bool keyed = send_key_table(g_hs->mission, g_hs->table, g_hs->keys,
                                          [&](const uint8_t* b, size_t n) { return send(slot, b, n, true); });
        if (!keyed) LOG("world: key table for client %d NOT all queued", slot + 1);
        g_hs->catchup.add(slot);  // every object's state, the parked ones too, to this joiner over the next ticks
    }
    if (g_hs && g_hs->mission == g_published_id) g_hs->tracker.snapshot(&ev);
    const size_t cap = net::kSnapshotMaxParts * net::kWorldEventsMax;
    if (ev.size() > cap) {
        LOG("world: snapshot for client %d: %zu events, cut to %zu (the events ring)", slot + 1, ev.size(), cap);
        ev.resize(cap);
    }
    const uint32_t ms = static_cast<uint32_t>(sim_game_time() * 1000.0);
    net::WorldSnapshotMsg head{};
    head.mission_id = mission_id;
    head.host_ms = ms;
    head.records = static_cast<uint16_t>(ev.size());
    head.parts = static_cast<uint8_t>((ev.size() + net::kWorldEventsMax - 1) / net::kWorldEventsMax);
    uint8_t buf[net::kWorldMaxMessage];
    bool ok = send(slot, buf, net::encode(head, buf, sizeof(buf)), true);
    size_t bytes = sizeof(head);
    uint32_t seq = 0;
    net::world_batches(ev.data(), ev.size(), net::kWorldEventsMax, [&](const net::WorldEventRec* r, size_t n) {
        const size_t len = net::encode_world_events(++seq, ms, r, n, buf, sizeof(buf));
        ok = ok && len && send(slot, buf, len, true);
        bytes += len;
    });
    LOG("world: snapshot for client %d: %zu events in %u parts (%zu bytes)%s", slot + 1, ev.size(),
        static_cast<unsigned>(head.parts), bytes, ok ? "" : "; NOT all queued");
    return ok;
}

namespace {

/// <returns>1 if obj was asleep and is now awake, 0 if it was awake already, -1 if it could not be read.</returns>
int wake_if_asleep(BYTE* obj, uint32_t awake, uint32_t asleep) {
    __try {
        uint32_t f = 0;
        std::memcpy(&f, obj + kObjFlags, 4);
        if ((f & awake) && !(f & asleep)) return 0;
        f = (f & ~asleep) | awake;
        std::memcpy(obj + kObjFlags, &f, 4);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// Host in flight, once a second: the lobby seats whose aircraft is lost (destroyed, or its flight never built), so a
// late joiner cannot pick them (the book refuses them). Logs each change. A seat a pilot took after the start, in a
// flight that has not started yet (built asleep), is woken as wake_held_seats does at the start, so the stream's awake
// event reaches the other PCs.
void poll_dead_seats(const void* msn, const SlotTable& t, const Om& om, double now) {
    static double next = 0;
    static const void* last_msn = nullptr;
    static uint32_t last_mission = 0;
    static std::vector<int8_t> state;  // per seat byte: -1 unknown, 0 open, 1 dead
    if (msn != last_msn || g_published_id != last_mission || now < next - 5.0) {
        last_msn = msn;
        last_mission = g_published_id;
        state.assign(net::kNoSeat, -1);
        next = 0;
    }
    if (now < next) return;
    next = now + 1.0;
    const std::vector<int> held = g_mode == Mode::Save ? host_lobby_held_seats() : std::vector<int>{};
    StreamMasks mk[2];
    const bool masks = !held.empty() && read_stream_masks(mk);
    PlayerFlight pf{};
    const int anchor = masks && read_player_flight(msn, &pf) ? pf.index : -1;
    for (const int seat : net::flight_seats(g_seat_flights)) {
        net::Seat st;
        if (!net::seat_from_byte(static_cast<uint8_t>(seat), &st)) continue;
        PlayerFlight f{};
        uint32_t id = 0xffffffffu;
        BYTE* obj = nullptr;
        int group = 0;
        double pos[3];
        uint32_t oid = 0;
        bool alive = false;
        const bool there = read_flight_at(msn, st.flight, &f) && st.member < f.members &&
                           read_member_id(t, f.slot, st.member, &id) && resolve_obj(om, id, &obj, &group) && group == 1 &&
                           world_object_state(obj, pos, &oid, &alive);
        const int8_t dead = there && alive ? 0 : 1;
        if (!dead && masks && st.flight != anchor && std::find(held.begin(), held.end(), seat) != held.end() &&
            wake_if_asleep(obj, mk[0].awake, mk[0].asleep) == 1)
            LOG("world: seats: held seat %d (flight %d, member %d) woken for its pilot", seat, st.flight, st.member);
        if (state[static_cast<size_t>(seat)] == dead) continue;
        if (state[static_cast<size_t>(seat)] != -1 || dead)
            LOG("world: lobby seat %d (flight %d, member %d) is %s", seat, st.flight, st.member,
                dead ? (there ? "lost (its aircraft is destroyed)" : "lost (it has no aircraft)") : "open again");
        state[static_cast<size_t>(seat)] = dead;
        host_lobby_seat_dead(seat, dead != 0);
    }
}

}  // namespace

void world_host_tick(double now, const double (*players)[3], int n_players, WorldSendFn send, WorldSendToFn send_to) {
    if (!g_world_host.load(std::memory_order_acquire) || !send || !send_to) return;
    if (!g_hs) g_hs = new (std::nothrow) HostStream;
    if (!g_hs) return;
    HostStream& hs = *g_hs;
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    HMODULE omm = GetModuleHandleW(L"ObjectManager.dll");
    if (!sm || !omm) return;
    void* msn = at_rva(sm, kRvaMsn);
    SlotTable t{};
    Om om;
    uint32_t player = 0xffffffffu;
    if (!read_slot_table(msn, &t) || !read_om(omm, &om) || !read_player_obj(msn, &player)) return;
    poll_dead_seats(msn, t, om, now);
    // A new flight (player epoch), a new published mission or a new slot array: everything starts over.
    if (hs.msn != msn || hs.slots != t.arr || hs.epoch != sim_player_change_epoch() || hs.mission != g_published_id) {
        hs.clock.clear();
        hs.tracker.clear();
        hs.msn = msn;
        hs.slots = t.arr;
        hs.epoch = sim_player_change_epoch();
        hs.mission = g_published_id;
        hs.next_events = now;
        hs.logged_start = false;
        hs.have_masks = read_stream_masks(hs.masks);
        if (hs.have_masks && (hs.masks[0].awake != hs.masks[1].awake || hs.masks[0].asleep != hs.masks[1].asleep ||
                              hs.masks[0].remote != hs.masks[1].remote))
            LOG("world: stream: note the aircraft and ground flag masks differ; each class uses its own");
        hs.gm = module_if(L"GroundMobileObject.dll", kGmStamp, kGmSize, "GroundMobileObject.dll");
        hs.nv = module_if(L"NavalObject.dll", kNvStamp, kNvSize, "NavalObject.dll");
        hs.af = module_if(L"AircraftFormation.dll", kAfStamp, kAfSize, "AircraftFormation.dll");
        hs.keys.build(key_slots(t, om));
        ++hs.table;
        if (hs.keys.truncated()) LOG("world: stream: the key table stops at %zu keys; later slots are not streamed",
                                     hs.keys.size());
        hs.catchup.restart();  // joiners still catching up get every object again, keyed by the new table
        hs.table_pending = true;
        hs.table_part = 0;
        hs.logged_table_fail = false;
    }
    // Clients already in the session get a new table now (again at each tick until it is queued); a joiner gets it
    // with its snapshot.
    if (hs.table_pending) {
        hs.table_pending = !send_key_table(
            hs.mission, hs.table, hs.keys, [&](const uint8_t* b, size_t n) { return send(b, n, true); }, &hs.table_part);
        if (hs.table_pending && !hs.logged_table_fail) {
            hs.logged_table_fail = true;
            LOG("world: stream: key table %u NOT all queued for the clients; sent again at each tick until it is",
                static_cast<unsigned>(hs.table));
        }
    }
    const bool have_masks = hs.have_masks;
    const uintptr_t gm = hs.gm, nv = hs.nv;
    const bool event_walk = now >= hs.next_events || now < hs.next_events - 2 * kEventEvery;
    if (event_walk) hs.next_events = now + kEventEvery;
    std::vector<net::WorldObjState2> out, all;  // due now; every streamed object (in key order, for the catch-up)
    std::vector<net::WorldEventRec> ev;
    int movers = 0, statics = 0, parked = 0, streamed = 0;
    for (int i = 0; i < t.count; ++i) {
        SlotRaw s{};
        if (!read_slot(t, i, &s)) break;
        if (s.formation == 0xffffffffu) continue;
        const uint8_t kind = static_cast<uint8_t>(i < t.first_ground ? net::KeyKind::Aircraft : net::KeyKind::Ground);
        if (event_walk && kind == static_cast<uint8_t>(net::KeyKind::Aircraft)) {  // the flight's current waypoint
            BYTE* fo = nullptr;
            int fg = 0;
            int wp = -1, wn = 0;
            const BYTE* ai = resolve_obj(om, s.formation, &fo, &fg) ? formation_ai(fo, hs.af) : nullptr;
            if (ai && read_waypoint(ai, &wp, &wn) && wp >= 0 && wp < 32767) {
                net::WorldSeen seen;
                seen.waypoint = static_cast<int16_t>(wp);
                hs.tracker.observe(kind, static_cast<uint16_t>(i), net::kFlightKey, seen, &ev);
            }
        }
        for (int m = 0; m < s.members; ++m) {
            ObjFull f;
            const bool ok = read_full(om, s.ids[m], gm, nv, &f);
            if (event_walk) {
                net::WorldSeen seen;
                seen.alive = ok && f.level < kDestroyedLevel;
                const StreamMasks& mk = hs.masks[f.group == 2 ? 1 : 0];
                seen.awake = ok && have_masks && (f.flags & mk.awake);
                seen.asleep = ok && have_masks && (f.flags & mk.asleep);
                seen.level = static_cast<int16_t>(ok ? f.level : 0);
                hs.tracker.observe(kind, static_cast<uint16_t>(i), static_cast<uint16_t>(m), seen, &ev);
            }
            if (!ok || f.level >= kDestroyedLevel) continue;
            if (!f.mover) {
                ++statics;
                continue;
            }
            ++movers;
            // The host's own jet and the clients' avatars travel as Phase 4 States, not here.
            if (s.ids[m] == player || host_drives_object(f.obj)) continue;
            double d = 1e30;
            for (int p = 0; p < n_players; ++p) {
                const double dx = players[p][0] - f.pose.pos[0], dy = players[p][1] - f.pose.pos[1],
                             dz = players[p][2] - f.pose.pos[2];
                const double dd = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (dd < d) d = dd;
            }
            const int key = hs.keys.key_of(static_cast<uint16_t>(i), m);
            if (key < 0) continue;
            net::WorldObjState2 q{};
            q.key = static_cast<uint16_t>(key);
            net::quantise(f.pose, &q);
            const double speed = std::sqrt(static_cast<double>(f.pose.vel[0]) * f.pose.vel[0] +
                                           static_cast<double>(f.pose.vel[1]) * f.pose.vel[1] +
                                           static_cast<double>(f.pose.vel[2]) * f.pose.vel[2]);
            const bool due = hs.clock.want(q.key, now, d, q, speed);
            ++streamed;
            if (hs.clock.parked(q.key, now)) ++parked;
            if (due) out.push_back(q);
            if (!hs.catchup.empty()) all.push_back(q);
        }
    }
    if (event_walk && now >= hs.next_waypoints) {  // every 10 s: the clients' formations cannot drift for long
        hs.next_waypoints = now + 10.0;
        hs.tracker.waypoints(&ev);
    }
    if (event_walk) {
        const BYTE* areas = nullptr;
        int n_areas = 0;
        if (read_areas_head(msn, &areas, &n_areas)) {
            for (int i = 0; i < n_areas; ++i) {
                AreaRaw ar{};
                if (!read_area(areas, i, &ar)) break;
                if (ar.active != 1) continue;
                for (int j = 0; j < ar.n_placed; ++j) {
                    PlacedRaw p{};
                    int16_t dmg = 0;
                    if (!read_placed(ar, j, &p) || !read_i16(ar.placed[j] + kPlacedDamage, &dmg)) continue;
                    net::WorldSeen seen;
                    seen.level = dmg;
                    hs.tracker.observe(static_cast<uint8_t>(net::KeyKind::Placed), static_cast<uint16_t>(i),
                                       static_cast<uint16_t>(p.index), seen, &ev);
                }
            }
        }
    }
    const uint32_t ms = static_cast<uint32_t>(now * 1000.0);
    uint8_t buf[net::kWorldMaxMessage];
    hs.parked = parked;
    hs.moving = streamed;
    net::world_batches(out.data(), out.size(), net::kWorldStatesMax, [&](const net::WorldObjState2* r, size_t n) {
        const size_t len = net::encode_world_states(++hs.seq, ms, hs.table, r, n, buf, sizeof(buf));
        if (len && send(buf, len, false)) {  // taken by every client: only then are these objects sent
            for (size_t k = 0; k < n; ++k) hs.clock.sent(r[k].key, now);
            hs.state_bytes += len;
            ++hs.msgs;
        } else {
            ++hs.send_fail;  // not marked: due again at the next tick
        }
    });
    hs.catchup.step(
        all.data(), all.size(), net::kCatchUpPerTick,
        [&](int slot, const net::WorldObjState2* r, size_t n) {
            const size_t len = net::encode_world_states(++hs.seq, ms, hs.table, r, n, buf, sizeof(buf));
            if (!len || !send_to(slot, buf, len, false)) return false;
            hs.state_bytes += len;
            ++hs.msgs;
            return true;
        },
        [&](int slot, bool complete) {
            LOG("world: stream: client %d %s every object's state (%zu objects)", slot + 1,
                complete ? "has had" : "left before it had", all.size());
        });
    net::world_batches(ev.data(), ev.size(), net::kWorldEventsMax, [&](const net::WorldEventRec* r, size_t n) {
        const size_t len = net::encode_world_events(++hs.eseq, ms, r, n, buf, sizeof(buf));
        if (!len || !send(buf, len, true)) ++hs.send_fail;
    });
    for (const net::WorldEventRec& e : ev)
        if (e.event == net::kEventDestroyed || e.event == net::kEventAwake || e.event == net::kEventAsleep)
            LOG("world: stream: event %s %c %03u.%02u", e.event == net::kEventDestroyed ? "destroyed"
                                                        : e.event == net::kEventAwake   ? "awake"
                                                                                        : "asleep",
                net::key_letter(e.kind), static_cast<unsigned>(e.a), static_cast<unsigned>(e.b));
    hs.states += out.size();
    hs.events += ev.size();
    if (!hs.logged_start) {
        hs.logged_start = true;
        hs.next_report = now + 10.0;
        LOG("world: stream on: %d moving and %d static mission objects; masks %s; key table %u: %zu keys in %zu slots",
            movers, statics, have_masks ? "read" : "NOT read (no wake-up events)", static_cast<unsigned>(hs.table),
            hs.keys.size(), hs.keys.slots().size());
    } else if (now >= hs.next_report) {
        hs.next_report = now + 10.0;
        LOG("world: stream: %llu states (%llu bytes in %llu messages), %llu events, %llu send failures so far; %d of %d "
            "streamed objects parked (every %.0f s)",
            hs.states, hs.state_bytes, hs.msgs, hs.events, hs.send_fail, hs.parked, hs.moving, net::kParkedEvery);
    }
}

namespace {

struct ClientStream {
    const BYTE* slots = nullptr;
    uint32_t epoch = 0, mission = 0;  // reset on a new flight or mission
    bool have_masks = false;
    StreamMasks masks[2];
    std::unordered_map<uint64_t, uint32_t> last_ms;  // per key: the newest state applied
    std::unordered_map<uint64_t, bool> destroyed;    // keys the host destroyed: late states are not written on the wreck
    int skip_parts = 0;  // WorldEvents parts of a snapshot for another mission: not applied
    int snapshot_parts = 0;  // WorldEvents parts still to come of our mission's snapshot
    uintptr_t af = 0;
    uint64_t applied = 0, stale = 0, missing = 0, not_remote = 0, events = 0, differing = 0, no_table = 0;
    double next_report = 0;
    bool logged_first = false;
    std::vector<net::WorldKeySlot> ours;  // our key slots, read at the reset while every object is still there
    net::KeyTableMatch match;             // the host's table against ours; empty: none, or for another mission
    uint8_t table = 0;
    bool matched = false;
};
ClientStream* g_cs = nullptr;

bool world_tables(SlotTable* t, Om* om, uint32_t* player);  // below, with the keys

// The host's key table (world join): kept whatever we fly, and matched against ours once we fly its mission.
net::KeyTableAssembly g_keys_in;
net::WorldKeyTable g_host_keys;
bool g_keys_new = false;

// Matches the host's table against ours once per table and flight; one log line. Fail closed: a slot that differs
// (another spawn outcome or other types) keeps no keys here, and a table for another mission none at all.
void match_keys(ClientStream& cs) {
    if ((cs.matched && !g_keys_new) || g_keys_in.slots().empty()) return;
    g_keys_new = false;
    cs.matched = true;
    cs.table = g_keys_in.table_id();
    cs.match = net::KeyTableMatch{};
    if (g_keys_in.mission() != cs.mission) {
        LOG("world: key table %u from the host is for mission 0x%08lx, not ours (0x%08lx): its states are not applied",
            static_cast<unsigned>(cs.table), static_cast<unsigned long>(g_keys_in.mission()),
            static_cast<unsigned long>(cs.mission));
        return;
    }
    cs.match = net::match_key_tables(g_host_keys, cs.ours);
    if (cs.match.differing.empty()) {
        LOG("world: key table %u from the host: %zu keys in %zu slots, all as ours", static_cast<unsigned>(cs.table),
            g_host_keys.size(), g_host_keys.slots().size());
        return;
    }
    auto members = [](const std::vector<net::WorldKeySlot>& v, uint16_t slot) {
        for (const net::WorldKeySlot& s : v)
            if (s.slot == slot) return static_cast<int>(s.members);
        return -1;
    };
    std::string list;
    for (size_t i = 0; i < cs.match.differing.size() && i < 8; ++i) {
        const uint16_t s = cs.match.differing[i];
        char one[64];
        std::snprintf(one, sizeof(one), "%s%u (host %d members, here %d)", i ? ", " : "", static_cast<unsigned>(s),
                      members(g_host_keys.slots(), s), members(cs.ours, s));
        list += one;
    }
    if (cs.match.differing.size() > 8) list += ", ...";
    LOG("world: key table %u from the host: %zu of %zu keys match ours; %zu slot(s) differ and get no states here: %s",
        static_cast<unsigned>(cs.table), cs.match.keys_ok, g_host_keys.size(), cs.match.differing.size(), list.c_str());
}

bool write_pose(BYTE* obj, int group, const net::ObjPose& p) {
    __try {
        std::memcpy(obj + kObjPos, p.pos, sizeof(p.pos));
        std::memcpy(obj + kObjAngles, p.ang, sizeof(p.ang));
        if (group == 1) {
            const double a[3] = {p.ang[0], p.ang[1], p.ang[2]};
            float m[9];
            replay_math::build_matrix(a, m);
            std::memcpy(obj + kObjVel, p.vel, sizeof(p.vel));
            std::memcpy(obj + kObjRates, p.rates, sizeof(p.rates));
            std::memcpy(obj + kObjMatrix, m, sizeof(m));
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool set_flags(BYTE* obj, uint32_t set, uint32_t clear) {
    __try {
        uint32_t f = 0;
        std::memcpy(&f, obj + kObjFlags, 4);
        f = (f & ~clear) | set;
        std::memcpy(obj + kObjFlags, &f, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Destroys a remote copy through its own primary slot 29, as the game's remote "destroyed" event does
// (network-recon §9.7), after checking the slot against the class DLL. 0 done, 1 refused, 2 faulted.
int destroy_copy(BYTE* obj) {
    uintptr_t fn = 0;
    __try {
        fn = reinterpret_cast<uintptr_t>((*reinterpret_cast<void***>(obj))[kSlotDestroy]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
    const uintptr_t ao = module_if(L"AircraftObject.dll", kAoStamp, kAoSize, "AircraftObject.dll");
    const uintptr_t go = module_if(L"GroundObject.dll", kGoStamp, kGoSize, "GroundObject.dll");
    if (!((ao && fn == ao + kRvaAoDestroy) || (go && fn == go + kRvaGoDestroy))) return 1;
    __try {
        reinterpret_cast<int(__fastcall*)(void*)>(fn)(obj);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

struct HookDef {
    DWORD rva;
    void* detour;
    void** original;
    const char* what;
    unsigned char prologue[9];  // the first bytes of the stock function (prologue_len of them)
    size_t prologue_len;
};

// Self-check before hooking: the function must start with the bytes the decompile was read from. Logs them once.
bool prologue_ok(HMODULE m, const HookDef& d) {
    const BYTE* f = static_cast<const BYTE*>(at_rva(m, d.rva));
    char hex[3 * sizeof(d.prologue) + 1] = {};
    for (size_t i = 0; i < d.prologue_len; ++i) std::snprintf(hex + 3 * i, 4, "%02x ", f[i]);
    const bool ok = std::memcmp(f, d.prologue, d.prologue_len) == 0;
    LOG("%s: prologue at +0x%lx is %s%s", d.what, static_cast<unsigned long>(d.rva), hex,
        ok ? "(as expected)" : "(NOT as expected: not hooked)");
    return ok;
}

// Placed record b of area a (by its +0x54 index), or null. pos: its place in the area's list.
BYTE* find_placed(const void* msn, int a, int b, int* pos = nullptr) {
    const BYTE* areas = nullptr;
    int n_areas = 0;
    AreaRaw ar{};
    if (!read_areas_head(msn, &areas, &n_areas) || a < 0 || a >= n_areas || !read_area(areas, a, &ar)) return nullptr;
    for (int j = 0; j < ar.n_placed; ++j) {
        PlacedRaw p{};
        if (read_placed(ar, j, &p) && p.index == b) {
            if (pos) *pos = j;
            return const_cast<BYTE*>(ar.placed[j]);
        }
    }
    return nullptr;
}

// A placed record's live object and its id. SEH only.
bool read_placed_object(const BYTE* rec, uint32_t* id, const void** obj) {
    __try {
        std::memcpy(id, rec + kPlacedId, sizeof(*id));
        std::memcpy(obj, rec + kPlacedObj, sizeof(*obj));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The live object of placed record b in area a, and its id: only while the id still resolves to the record's own object,
// so an id the game has given to a later object is not taken for the base object.
bool placed_object(const Om& om, int a, int b, uint32_t* id, BYTE** obj) {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    const BYTE* rec = sm ? find_placed(at_rva(sm, kRvaMsn), a, b) : nullptr;
    const void* live = nullptr;
    int group = 0;
    return rec && read_placed_object(rec, id, &live) && live && resolve_obj(om, *id, obj, &group) && group != 0 &&
           *obj == live;
}

bool write_i16(BYTE* p, int16_t v) {
    __try {
        std::memcpy(p, &v, 2);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The game's two calls that show a structure's damage: refresh its model from the record (fastcall(record)) and destroy
// it with its effect (thiscall(mission targets, placed id)). Neither takes the mission's lock. See lazy-sf2-recon.
constexpr DWORD kRvaStructureShow = 0x3a6e0, kRvaStructureDestroy = 0x3c690;
constexpr size_t kMsnLock = 0xf370;  // the CRITICAL_SECTION around the game's own damage to these records

/// <returns>SingleMission.dll if both calls can be made (the expected build and first bytes, checked once per loaded
/// image), else null. Game thread.</returns>
HMODULE structure_calls_module() {
    static HMODULE checked = nullptr;
    static bool ok = false;
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    if (!sm) return nullptr;
    if (sm != checked) {
        static const HookDef kCalls[] = {
            {kRvaStructureShow, nullptr, nullptr, "world: SingleMission structure model refresh",
             {0x55, 0x8b, 0xec, 0x83, 0xec, 0x24, 0x56, 0x8b, 0xf1}, 9},
            {kRvaStructureDestroy, nullptr, nullptr, "world: SingleMission structure destroy",
             {0x55, 0x8b, 0xec, 0x8b, 0x55, 0x08, 0x83, 0xfa, 0xff}, 9},
        };
        checked = sm;
        ok = is_expected_build(sm, kSmStamp, kSmSize, "SingleMission.dll (structures)") && prologue_ok(sm, kCalls[0]) &&
             prologue_ok(sm, kCalls[1]);
    }
    return ok ? sm : nullptr;
}

/// <summary>One structure's record for placed_apply. Every step is SEH-guarded.</summary>
struct StructureRecord {
    HMODULE sm;
    BYTE* msn;
    BYTE* rec;
    uint32_t id;  // placed_id of its area and place in the list
    const Om* om;
    const StreamMasks* masks;  // aircraft, ground
    const char* why = "the call failed";  // for a NOT shown line

    bool write_damage(int v) { return write_i16(rec + kPlacedDamage, static_cast<int16_t>(v)); }
    bool refresh() {
        __try {
            reinterpret_cast<void(__fastcall*)(void*)>(at_rva(sm, kRvaStructureShow))(rec);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
    bool destroy_building() {
        __try {
            reinterpret_cast<void(__fastcall*)(void*, void*, uint32_t)>(at_rva(sm, kRvaStructureDestroy))(
                msn + kOffTargets, nullptr, id);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        int16_t now = 0;
        return read_i16(rec + kPlacedDamage, &now) && now >= 100;
    }
    bool destroy_object() {
        why = "the object was not destroyed";
        uint32_t oid = 0;
        const void* live = nullptr;
        BYTE* obj = nullptr;
        int group = 0;
        if (!om || !masks || !read_placed_object(rec, &oid, &live) || !live || !resolve_obj(*om, oid, &obj, &group) ||
            group == 0 || obj != live)
            return false;
        const StreamMasks& mk = masks[group == 2 ? 1 : 0];
        if (!set_flags(obj, mk.awake, mk.asleep) || destroy_copy(obj) != 0) return false;
        why = "the call failed";
        return true;
    }
    bool clear_object() {
        __try {
            std::memset(rec + kPlacedObj, 0, sizeof(void*));
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
};

// Reads and shows under the mission's lock, which is released also after a fault. SEH only.
PlacedShown show_structure_locked(StructureRecord& r, int value, bool snapshot) {
    PlacedShown shown = PlacedShown::NotShown;
    __try {
        CRITICAL_SECTION* const lock = reinterpret_cast<CRITICAL_SECTION*>(r.msn + kMsnLock);
        EnterCriticalSection(lock);
        __try {
            int16_t now = 0;
            uint32_t oid = 0;
            const void* obj = nullptr;
            if (read_i16(r.rec + kPlacedDamage, &now) && read_placed_object(r.rec, &oid, &obj))
                shown = placed_apply(placed_show(now, value, obj != nullptr, snapshot), value, obj != nullptr, r);
        } __finally {
            LeaveCriticalSection(lock);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        shown = PlacedShown::NotShown;
    }
    return shown;
}

// This flight's structure lines, for the log (game thread).
uint32_t g_structures_shown = 0, g_structures_written = 0, g_structures_not_shown = 0;

/// <summary>Shows the host's damage (0..100) of structure index of area here. snapshot: it is state from before we
/// joined, not something that just happened. Game thread.</summary>
void show_structure(const Om& om, const StreamMasks* masks, int area, int index, int value, bool snapshot) {
    PlacedShown shown = PlacedShown::NotShown;
    const char* why = "the build check";
    if (HMODULE sm = structure_calls_module()) {
        why = "no record";
        BYTE* const msn = static_cast<BYTE*>(at_rva(sm, kRvaMsn));
        int pos = 0;
        if (BYTE* rec = find_placed(msn, area, index, &pos)) {
            StructureRecord r{sm, msn, rec, placed_id(static_cast<uint16_t>(area), static_cast<uint16_t>(pos)), &om, masks};
            shown = show_structure_locked(r, value, snapshot);
            why = r.why;
        }
    }
    if (shown == PlacedShown::Nothing) return;
    if (shown == PlacedShown::NotShown) {
        if (placed_log_due(++g_structures_not_shown))
            LOG("world: stream: structure P %03u.%02u damage %d: NOT shown (%s)", static_cast<unsigned>(area),
                static_cast<unsigned>(index), value, why);
        return;
    }
    if (!log_milestone(shown == PlacedShown::Written ? ++g_structures_written : ++g_structures_shown)) return;
    LOG("world: stream: structure P %03u.%02u damage %d: %s", static_cast<unsigned>(area), static_cast<unsigned>(index),
        value,
        shown == PlacedShown::Refreshed   ? "refreshed"
        : shown == PlacedShown::Destroyed ? "destroyed"
        : shown == PlacedShown::Written   ? "written, no model change"
                                          : "object destroyed");
}

/// <summary>Our world is ours again: the host's flight is over or the session is gone. Only a success marks the world
/// ended and tells the player. A failure is logged once per flight and kept pending: the game step retries it every
/// 2 s while the flight runs and the world is remote. Game thread.</summary>
void hand_world_back(const char* reason, const wchar_t* text, net::client_logic::HandBack kind) {
    g_hand_kind = kind;
    g_hand_pending = true;
    g_hand_reason = reason;
    g_hand_text = text;
    const double now = static_cast<double>(GetTickCount64()) / 1000.0;
    if (now < g_hand_next_try) return;
    g_hand_next_try = now + 2.0;
    gun_states_hand_back();  // all guns off before the AI gets the world back
    flak_hand_back();
    const int n = world_set_remote_all(false);
    if (n >= 0) radar_states_hand_back();  // the local AI starts from radars that are off
    if (n < 0) {
        if (!g_hand_fail_logged) {
            g_hand_fail_logged = true;
            LOG("world: join: %s, but handing the world back failed; trying again every 2 s", reason);
        }
        return;
    }
    g_hand_pending = false;
    g_world_ended = true;
    LOG("world: join: %s; the world is ours again (%d objects handed back)", reason, n);
    flight_message(text);
}

}  // namespace

void world_client_hand_back_tick() {
    if (!g_hand_pending) return;
    const bool remote = g_remote_on.load(std::memory_order_acquire);
    if (!g_join || g_flying_id == 0 || g_world_ended || !remote) {  // the flight is over or the world is ours already
        g_hand_pending = false;
        return;
    }
    const double now = static_cast<double>(GetTickCount64()) / 1000.0;
    if (net::client_logic::hand_back_retry_due(g_hand_pending, true, remote, g_world_ended, now, g_hand_next_try)) {
        const std::string reason = g_hand_reason;  // a copy: hand_world_back assigns g_hand_reason itself
        hand_world_back(reason.c_str(), g_hand_text, g_hand_kind);
    }
}

void world_client_session_lost(const char* why) {
    if (!g_join || g_flying_id == 0 || g_world_ended || !g_remote_on.load(std::memory_order_acquire)) return;
    const std::string reason = std::string("the session ended (") + why + ")";
    hand_world_back(reason.c_str(), L"The host is not answering. You fly on alone.", net::client_logic::HandBack::SessionLost);
}

void world_client_apply(const uint8_t* data, size_t len, double host_now) {
    if (g_join && net::peek_world_type(data, len) == static_cast<uint8_t>(net::WorldType::WorldKeyTable)) {
        net::WorldKeyTableHead kh;
        const net::WorldKeySlot* ks = nullptr;
        if (net::decode_key_table_part(data, len, kh, &ks) == net::Status::Ok && g_keys_in.add(kh, ks)) {
            g_host_keys.build(g_keys_in.slots());
            g_keys_new = true;
        }
    }
    if (!g_join || g_flying_id == 0) return;
    const uint8_t wt_in = net::peek_world_type(data, len);
    if (wt_in == static_cast<uint8_t>(net::WorldType::WorldEnd)) {
        net::WorldEndMsg we;
        if (net::decode(data, len, we) != net::Status::Ok) return;
        // No launch number of its own (a plain connect): the mission alone decides.
        const uint32_t launch = lobby_flown_launch();
        const uint32_t flying_launch = launch ? launch : we.launch_seq;
        if (net::client_logic::world_end_applies(we.mission_id, we.launch_seq, g_flying_id, flying_launch, g_world_ended)) {
            hand_world_back("the host left the flight", L"The host has left the flight. You fly on alone.",
                            net::client_logic::HandBack::WorldEnd);
        } else if (!g_end_ignored_logged) {
            g_end_ignored_logged = true;
            LOG("world: join: a WorldEnd was ignored (%s): message mission 0x%08lx launch %u, ours 0x%08lx launch %u",
                g_world_ended ? "already ended" : we.mission_id != g_flying_id ? "other mission" : "other launch",
                static_cast<unsigned long>(we.mission_id), static_cast<unsigned>(we.launch_seq),
                static_cast<unsigned long>(g_flying_id), static_cast<unsigned>(flying_launch));
        }
        return;
    }
    if (g_world_ended && (wt_in == static_cast<uint8_t>(net::WorldType::WorldStates) ||
                          wt_in == static_cast<uint8_t>(net::WorldType::RadarStates) ||
                          wt_in == static_cast<uint8_t>(net::WorldType::GunStates) ||
                          wt_in == static_cast<uint8_t>(net::WorldType::FlakBursts) ||
                          wt_in == static_cast<uint8_t>(net::WorldType::WorldEvents) ||
                          wt_in == static_cast<uint8_t>(net::WorldType::MissionClock) ||
                          wt_in == static_cast<uint8_t>(net::WorldType::SeatState) ||
                          wt_in == static_cast<uint8_t>(net::WorldType::WorldSnapshot))) {
        if (!g_end_drop_logged) {
            g_end_drop_logged = true;
            LOG("world: join: the host's flight has ended; its stream is dropped");
        }
        return;
    }

    seat_state_retry();
    if (!g_cs) g_cs = new (std::nothrow) ClientStream;
    if (!g_cs) return;
    ClientStream& cs = *g_cs;
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    HMODULE omm = GetModuleHandleW(L"ObjectManager.dll");
    if (!sm || !omm) return;
    void* msn = at_rva(sm, kRvaMsn);
    SlotTable t{};
    Om om;
    uint32_t player = 0xffffffffu;
    if (!read_slot_table(msn, &t) || !read_om(omm, &om) || !read_player_obj(msn, &player)) return;
    if (cs.slots != t.arr || cs.epoch != sim_player_change_epoch() || cs.mission != g_flying_id) {
        cs.slots = t.arr;
        cs.epoch = sim_player_change_epoch();
        cs.mission = g_flying_id;
        cs.last_ms.clear();
        cs.destroyed.clear();
        cs.snapshot_parts = 0;
        g_structures_shown = g_structures_written = g_structures_not_shown = 0;
        cs.have_masks = read_stream_masks(cs.masks);
        cs.af = module_if(L"AircraftFormation.dll", kAfStamp, kAfSize, "AircraftFormation.dll");
        cs.ours = key_slots(t, om);
        cs.matched = false;
    }
    match_keys(cs);
    if (!cs.have_masks) return;
    BYTE* own_jet = nullptr;  // never written from the stream
    int own_group = 0;
    if (!resolve_obj(om, player, &own_jet, &own_group)) own_jet = nullptr;
    auto object_of = [&](uint8_t kind, uint16_t a, uint16_t b, BYTE** obj, int* group) {
        uint32_t id = 0;
        if (kind != 1 && kind != 2) return false;
        if (a >= t.count || (kind == 1) != (a < t.first_ground)) return false;
        return read_member_id(t, a, b, &id) && id != player && resolve_obj(om, id, obj, group) && *group != 0;
    };
    const uint8_t wt = net::peek_world_type(data, len);
    if (wt == static_cast<uint8_t>(net::WorldType::WorldSnapshot)) {
        net::WorldSnapshotMsg sn;
        if (net::decode(data, len, sn) != net::Status::Ok) return;
        LOG("world: snapshot from the host: mission 0x%08lx, %u events in %u parts at host time %.1f s (ours %.1f s)%s",
            static_cast<unsigned long>(sn.mission_id), static_cast<unsigned>(sn.records),
            static_cast<unsigned>(sn.parts), sn.host_ms / 1000.0, sim_game_time(),
            sn.mission_id == g_flying_id ? "" : "; ANOTHER mission: its parts are not applied");
        if (sn.mission_id != g_flying_id) cs.skip_parts = sn.parts;
        cs.snapshot_parts = sn.mission_id == g_flying_id ? sn.parts : 0;
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::HitApply)) {
        hits_client_apply(data, len);
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::LogEntry)) {
        kill_log_client_apply(data, len);
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::RadarStates)) {
        radar_states_apply(data, len);
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::GunStates)) {
        gun_states_apply(data, len);
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::FlakBursts)) {
        flak_apply(data, len, host_now);
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::WeaponLaunch)) {
        weapons_apply_launch(data, len, host_now);
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::MissileEnd)) {
        missile_end_client_apply(data, len);
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::MissilePath)) {
        missile_path_client_apply(data, len);
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::MissionClock)) {
        mission_clock_apply(data, len, host_now);
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::HandoverDone)) {
        handover_client_message(data, len);
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::SeatState)) {
        seat_state_apply(data, len, host_now);
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::Loadout) || wt == static_cast<uint8_t>(net::WorldType::Consumables) ||
        wt == static_cast<uint8_t>(net::WorldType::DamageState) || wt == static_cast<uint8_t>(net::WorldType::Countermeasure)) {
        uint16_t peer = 0;
        if (len >= sizeof(net::Header) + 2) std::memcpy(&peer, data + sizeof(net::Header), 2);
        if (wt <= static_cast<uint8_t>(net::WorldType::Consumables) || wt == static_cast<uint8_t>(net::WorldType::Countermeasure))
            stores_apply(data, len, client_avatar_object(peer));
        else damage_apply(data, len, client_avatar_object(peer));
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::AvatarState)) {
        net::AvatarStateMsg am;
        if (net::decode(data, len, am) == net::Status::Ok) world_avatar_apply(data, len, client_avatar_object(am.peer));
        return;
    }
    if (wt == static_cast<uint8_t>(net::WorldType::WorldStates)) {
        net::WorldStatesHead h;
        const net::WorldObjState2* r = nullptr;
        if (net::decode_world_states(data, len, h, &r) != net::Status::Ok) return;
        double age = host_now - h.host_ms / 1000.0;
        if (!(age > 0)) age = 0;
        if (age > 1.0) age = 1.0;
        for (size_t i = 0; i < h.count; ++i) {
            net::WorldObjState2 q;
            std::memcpy(&q, &r[i], sizeof(q));
            if (!cs.matched || h.table != cs.table || cs.match.ok.empty()) {
                ++cs.no_table;
                continue;
            }
            uint16_t slot = 0;
            uint8_t member = 0;
            size_t entry = 0;
            if (!g_host_keys.member_of(q.key, &slot, &member, &entry)) {
                ++cs.missing;
                continue;
            }
            if (entry >= cs.match.ok.size() || !cs.match.ok[entry]) {
                ++cs.differing;
                continue;
            }
            const uint8_t kind = static_cast<uint8_t>(slot < t.first_ground ? net::KeyKind::Aircraft : net::KeyKind::Ground);
            BYTE* obj = nullptr;
            int group = 0;
            if (!object_of(kind, slot, member, &obj, &group)) {
                ++cs.missing;
                continue;
            }
            if (obj == own_jet || obj == sim_player_object()) {
                static uint32_t logged_epoch = 0xffffffffu;
                if (logged_epoch != sim_player_epoch()) {
                    logged_epoch = sim_player_epoch();
                    LOG("world: ERR stream: a host state (key %u, kind %u, %u:%u) targets our own jet %p; skipped",
                        static_cast<unsigned>(q.key), static_cast<unsigned>(kind), static_cast<unsigned>(slot),
                        static_cast<unsigned>(member), obj);
                }
                continue;
            }
            if (client_drives_object(obj) || cs.destroyed.count(net::world_key(kind, slot, member))) continue;
            uint32_t flags = 0;
            if (!read_flags(obj, &flags) || !(flags & cs.masks[group == 2 ? 1 : 0].remote)) {
                ++cs.not_remote;
                continue;
            }
            uint32_t& last = cs.last_ms[net::world_key(kind, slot, member)];
            if (h.host_ms < last) {
                ++cs.stale;
                continue;
            }
            last = h.host_ms;
            net::ObjPose p;
            net::dequantise(q, &p);
            for (int k = 0; k < 3; ++k) p.pos[k] += p.vel[k] * age;  // to the host's present
            if (write_pose(obj, group, p)) ++cs.applied;
        }
        if (!cs.logged_first) {
            cs.logged_first = true;
            cs.next_report = host_now + 10.0;
            LOG("world: stream: first states from the host (%u objects, %.0f ms old)", static_cast<unsigned>(h.count),
                age * 1000.0);
        }
    } else if (wt == static_cast<uint8_t>(net::WorldType::WorldEvents)) {
        net::WorldEventsHead h;
        const net::WorldEventRec* r = nullptr;
        if (net::decode_world_events(data, len, h, &r) != net::Status::Ok) return;
        if (cs.skip_parts > 0) {
            --cs.skip_parts;
            return;
        }
        const bool snapshot = cs.snapshot_parts > 0;  // the parts follow their head on the reliable channel
        if (snapshot) --cs.snapshot_parts;
        for (size_t i = 0; i < h.count; ++i) {
            net::WorldEventRec e;
            std::memcpy(&e, &r[i], sizeof(e));
            ++cs.events;
            if (e.event == net::kEventWaypoint && e.kind == static_cast<uint8_t>(net::KeyKind::Aircraft) &&
                e.b == net::kFlightKey) {
                PlayerFlight pf{};
                const bool own = read_player_flight(msn, &pf) && pf.slot == e.a;
                if (!apply_host_waypoint(waypoint_policy(), own)) continue;
                SlotRaw sr{};
                BYTE* fo = nullptr;
                int fg = 0, cur = -1, count = 0;
                BYTE* ai = e.a < t.count && read_slot(t, e.a, &sr) && sr.formation != 0xffffffffu &&
                                   resolve_obj(om, sr.formation, &fo, &fg)
                               ? formation_ai(fo, cs.af)
                               : nullptr;
                if (!ai || !read_waypoint(ai, &cur, &count)) {
                    LOG("world: stream: waypoint %d for flight slot %u: the formation is not readable here", e.value,
                        static_cast<unsigned>(e.a));
                    continue;
                }
                if (cur == e.value) continue;
                const int r3 = set_waypoint(ai, cs.af, e.value);
                LOG("world: stream: flight slot %u%s follows the host to waypoint %d (was %d of %d): %s",
                    static_cast<unsigned>(e.a), own ? " (ours)" : "", e.value, cur, count,
                    r3 == 0 ? "set" : r3 == 1 ? "NOT set (unexpected slot)" : "FAULTED");
                continue;
            }
            if (e.event == net::kEventPlacedDamage && e.kind == static_cast<uint8_t>(net::KeyKind::Placed)) {
                show_structure(om, cs.masks, e.a, e.b, e.value, snapshot);
                continue;
            }
            BYTE* obj = nullptr;
            int group = 0;
            if (!object_of(e.kind, e.a, e.b, &obj, &group)) continue;
            const StreamMasks& mk = cs.masks[group == 2 ? 1 : 0];
            if (e.event == net::kEventAwake) {
                set_flags(obj, mk.awake, mk.asleep);
            } else if (e.event == net::kEventAsleep) {
                set_flags(obj, mk.asleep, mk.awake);
            } else if (e.event == net::kEventDestroyed) {
                cs.destroyed[net::world_key(e.kind, e.a, e.b)] = true;
                const int r2 = destroy_copy(obj);
                LOG("world: stream: %c %03u.%02u destroyed on the host: %s", net::key_letter(e.kind),
                    static_cast<unsigned>(e.a), static_cast<unsigned>(e.b),
                    r2 == 0 ? "destroyed here" : r2 == 1 ? "not destroyed (its class is not checked)" : "FAULTED");
            }
        }
    }
    if (cs.logged_first && host_now >= cs.next_report) {
        cs.next_report = host_now + 10.0;
        LOG("world: stream: %llu states applied, %llu stale, %llu without an object, %llu not remote, %llu for slots "
            "that differ from ours, %llu before the host's key table, %llu events",
            cs.applied, cs.stale, cs.missing, cs.not_remote, cs.differing, cs.no_table, cs.events);
    }
}

uint16_t world_key_of(void* obj) {
    SlotTable t{};
    Om om;
    if (!obj || !world_tables(&t, &om, nullptr)) return kNoWorldKey;
    const bool host = g_world_host.load(std::memory_order_acquire) && g_hs;
    const net::WorldKeyTable* k = host ? &g_hs->keys : (g_join && g_cs && g_cs->matched ? &g_host_keys : nullptr);
    if (!k) return kNoWorldKey;
    for (size_t e = 0; e < k->slots().size(); ++e) {
        const net::WorldKeySlot& ks = k->slots()[e];
        if (!host && (e >= g_cs->match.ok.size() || !g_cs->match.ok[e])) continue;
        SlotRaw s{};
        if (!ks.members || !read_slot(t, ks.slot, &s)) continue;
        for (int m = 0; m < s.members && m < ks.members; ++m) {
            BYTE* o = nullptr;
            int group = 0;
            if (resolve_obj(om, s.ids[m], &o, &group) && o == obj) return static_cast<uint16_t>(k->key_of(ks.slot, m));
        }
    }
    return kNoWorldKey;
}

void* world_obj_of(uint16_t key) {
    SlotTable t{};
    Om om;
    if (!world_tables(&t, &om, nullptr)) return nullptr;
    const bool host = g_world_host.load(std::memory_order_acquire) && g_hs;
    const net::WorldKeyTable* k = host ? &g_hs->keys : (g_join && g_cs && g_cs->matched ? &g_host_keys : nullptr);
    uint16_t slot = 0;
    uint8_t member = 0;
    size_t entry = 0;
    if (!k || !k->member_of(key, &slot, &member, &entry)) return nullptr;
    if (!host && (entry >= g_cs->match.ok.size() || !g_cs->match.ok[entry])) return nullptr;
    const uint8_t kind = static_cast<uint8_t>(slot < t.first_ground ? net::KeyKind::Aircraft : net::KeyKind::Ground);
    return world_object_of_key(kind, slot, member, nullptr);
}

namespace {

// ---- a player's jet state (T7): radar lock and configuration ----

// AircraftObject: the radar block (state +0x970, stage +0x974, target +0x988), the state word +0x5f0, and the detect
// interface at +0x24 (vtable +0x94374): slot 20 sets the mode, 21 the target by id, 22 is the RWR input
// (shooter id, stage, frequency, CW). See lazy-sf2-recon: recon-notes §27 and network-recon §10.19.
constexpr size_t kObjRadarState = 0x970, kObjRadarStage = 0x974, kObjRadarTarget = 0x988, kObjStateWord = 0x5f0;
constexpr size_t kObjId = 0x08, kObjDetect = 0x24, kObjData = 0x380, kDataTrackFreq = 0x920, kDataCw = 0x92a;
constexpr DWORD kRvaAoDetectVtable = 0x94374, kRvaAoSetMode = 0x40ca0, kRvaAoSetTarget = 0x40cd0, kRvaAoRwr = 0x41dc0;
constexpr size_t kDetectSetMode = 20, kDetectSetTarget = 21, kDetectRwr = 22;

struct OwnJet {
    int state = 0, stage = 0;
    uint32_t target_id = 0xffffffffu;
    uint32_t word = 0;
};
bool read_own_jet(const BYTE* obj, OwnJet* j) {
    __try {
        std::memcpy(&j->state, obj + kObjRadarState, 4);
        std::memcpy(&j->stage, obj + kObjRadarStage, 4);
        const BYTE* t = *reinterpret_cast<const BYTE* const*>(obj + kObjRadarTarget);
        j->target_id = t ? *reinterpret_cast<const uint32_t*>(t + kObjId) : 0xffffffffu;
        std::memcpy(&j->word, obj + kObjStateWord, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The stable key (aircraft slot and member) of an object id, from the mission's slot table.
bool key_of_id(const SlotTable& t, uint32_t id, uint16_t* a, uint16_t* b) {
    if (id == 0xffffffffu) return false;
    for (int i = 0; i < t.count && i < t.first_ground; ++i) {
        SlotRaw s{};
        if (!read_slot(t, i, &s)) return false;
        for (int m = 0; m < s.members; ++m)
            if (s.ids[m] == id) {
                *a = static_cast<uint16_t>(i);
                *b = static_cast<uint16_t>(m);
                return true;
            }
    }
    return false;
}

// 0 done, 1 an interface or slot is not the one we read, 2 faulted.
int detect_call(BYTE* obj, uintptr_t ao, size_t slot, DWORD rva, int arg) {
    __try {
        BYTE* iface = obj + kObjDetect;
        void** vt = *reinterpret_cast<void***>(iface);
        if (reinterpret_cast<uintptr_t>(vt) != ao + kRvaAoDetectVtable ||
            reinterpret_cast<uintptr_t>(vt[slot]) != ao + rva)
            return 1;
        reinterpret_cast<void(__fastcall*)(void*, void*, int)>(vt[slot])(iface, nullptr, arg);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

}  // namespace

namespace {

// The target's RWR hears the shooter's lock (what the game's own radar update does once per lock, skipped for a
// REMOTEOBJECT shooter). 0 done, 1 refused, 2 faulted.
int rwr_lock(BYTE* target, const BYTE* shooter, uintptr_t ao) {
    __try {
        const uint32_t shooter_id = *reinterpret_cast<const uint32_t*>(shooter + kObjId);
        const BYTE* data = *reinterpret_cast<const BYTE* const*>(shooter + kObjData);
        if (!data) return 1;
        float freq = 0;
        int16_t cw = 0;
        std::memcpy(&freq, data + kDataTrackFreq, 4);
        std::memcpy(&cw, data + kDataCw, 2);
        BYTE* iface = target + kObjDetect;
        void** vt = *reinterpret_cast<void***>(iface);
        if (reinterpret_cast<uintptr_t>(vt) != ao + kRvaAoDetectVtable ||
            reinterpret_cast<uintptr_t>(vt[kDetectRwr]) != ao + kRvaAoRwr)
            return 1;
        reinterpret_cast<void(__fastcall*)(void*, void*, uint32_t, int, float, int)>(vt[kDetectRwr])(
            iface, nullptr, shooter_id, 3, freq, cw);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

bool write_config(BYTE* obj, uint16_t config) {
    __try {
        uint32_t w = 0;
        std::memcpy(&w, obj + kObjStateWord, 4);
        w = (w & ~static_cast<uint32_t>(net::kAvatarConfigMask)) | config;
        std::memcpy(obj + kObjStateWord, &w, 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct AvatarTx {
    net::AvatarStateMsg last{};
    bool have = false;
    uint16_t seq = 0;
    uint32_t epoch = 0;
    double sent_at = 0;  // game time of the last send
};
AvatarTx g_atx;  // game thread
net::AvatarStateMsg g_arx[1 + net::kMaxClients] = {};  // per peer: the last state applied (host 0, clients 1..kMaxClients)
bool g_arx_have[1 + net::kMaxClients] = {};            // ... and whether one came this flight (its controls are kept on the avatar)
uint32_t g_arx_epoch = 0xffffffffu;  // none yet: the first flight is epoch 0
uintptr_t g_arx_ao = 0;  // AircraftObject, checked once per player epoch
// Per peer: what its avatar's radar was last set to, so that a missile starting or ending changes the mode.
struct AvatarRadar {
    const void* avatar = nullptr;  // null: no state applied to an avatar this flight
    uint32_t target = 0xffffffffu;
    uint8_t mode = 0;
    bool unresolved = false;  // the lock's target was not here: tried again at retry_at
    bool rwr_due = false;     // ... and it has not heard the lock yet
    uint64_t retry_at = 0;    // GetTickCount64
};
AvatarRadar g_aradar[1 + net::kMaxClients] = {};

bool target_alive(const BYTE* obj) {
    __try {
        int level = 0;
        std::memcpy(&level, obj + kObjDamage, 4);
        return level < kDestroyedLevel;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

void world_avatar_tick(void* player, uint16_t own_peer, AvatarSendFn send) {
    if (!player || !send) return;
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    if (!sm) return;
    SlotTable t{};
    OwnJet j;
    if (!read_slot_table(at_rva(sm, kRvaMsn), &t) || !read_own_jet(static_cast<const BYTE*>(player), &j)) return;
    if (g_atx.epoch != sim_player_epoch()) g_atx = AvatarTx{{}, false, 0, sim_player_epoch(), 0};
    net::AvatarStateMsg m{};
    m.peer = own_peer;
    uint16_t a = 0, b = 0;
    const bool keyed = key_of_id(t, j.target_id, &a, &b);
    m.radar_mode = net::radar_mode_of(j.state, j.stage, keyed);
    if (keyed && m.radar_mode >= 2) {
        m.target_kind = static_cast<uint8_t>(net::KeyKind::Aircraft);
        m.target_a = a;
        m.target_b = b;
    }
    m.config = static_cast<uint16_t>(j.word & net::kAvatarConfigMask);
    JetControls jc;
    if (jet_read_controls(player, &jc)) {
        m.throttle = net::throttle_to_wire(jc.throttle);
        m.engines = jc.engines;
        m.engine_count = jc.engine_count;
        m.guns = jc.guns;
    } else if (g_atx.have) {
        m.throttle = g_atx.last.throttle;
        m.engines = g_atx.last.engines;
        m.engine_count = g_atx.last.engine_count;
    }  // else engine count 0: no avatar's engines are switched
    const double now = sim_game_time();
    if (g_atx.have && !net::avatar_state_due(g_atx.last, m, now - g_atx.sent_at)) return;
    m.seq = ++g_atx.seq;
    uint8_t buf[sizeof(m)];
    const size_t n = net::encode(m, buf, sizeof(buf));
    if (!n || !send(buf, n)) return;  // tried again next step
    if (!g_atx.have || m.radar_mode != g_atx.last.radar_mode || m.target_a != g_atx.last.target_a ||
        m.target_b != g_atx.last.target_b || m.engines != g_atx.last.engines || m.guns != g_atx.last.guns)
        LOG("world: jet state: radar mode %u, target %s%03u.%02u, config 0x%04x, throttle %u/255, engines 0x%02x, guns %u "
            "(sent)",
            static_cast<unsigned>(m.radar_mode), m.target_kind ? "A " : "none ", static_cast<unsigned>(m.target_a),
            static_cast<unsigned>(m.target_b), static_cast<unsigned>(m.config), static_cast<unsigned>(m.throttle),
            static_cast<unsigned>(m.engines), static_cast<unsigned>(m.guns));
    g_atx.last = m;
    g_atx.have = true;
    g_atx.sent_at = now;
}

void world_avatar_resend() { g_atx.have = false; }

namespace {
// The aircraft that is each peer's avatar here, for the pilot head sync, and the aircraft generation it was bound
// at: any aircraft destroyed since means the address may be another aircraft's, until the avatar's next step rebinds.
const void* g_head_obj[1 + net::kMaxClients] = {};
uint32_t g_head_gen[1 + net::kMaxClients] = {};
void head_bind(int peer, const void* avatar) {
    g_head_obj[peer] = avatar;
    g_head_gen[peer] = g_aircraft_generation.load(std::memory_order_acquire);
}
}  // namespace

void anim_forget(int peer);

void world_avatar_forget(int peer) {
    if (peer >= 0 && net::valid_peer_id(peer)) {
        anim_forget(peer);
        g_head_obj[peer] = nullptr;
        g_arx[peer] = net::AvatarStateMsg{};
        g_arx_have[peer] = false;
        g_aradar[peer] = {};
    }
}

void world_avatar_session_reset() {
    g_atx = AvatarTx{{}, false, 0, sim_player_epoch(), 0};  // our state goes out again
    for (auto& o : g_head_obj) o = nullptr;
    for (auto& p : g_arx) p = net::AvatarStateMsg{};
    for (bool& h : g_arx_have) h = false;
    for (auto& r : g_aradar) r = {};
    for (int p = 0; p <= net::kMaxClients; ++p) anim_forget(p);
    hits_session_reset();
    missile_end_reset();
    building_session_reset();
    kill_log_reset();
    base_wake_reset();
    weapons_ai_launches_reset();
}

int world_area_index(const void* msn, const void* area) {
    const BYTE* arr = nullptr;
    int count = 0;
    if (!read_areas_head(msn, &arr, &count) || !arr) return -1;
    const BYTE* const a = static_cast<const BYTE*>(area);
    if (a < arr) return -1;
    const size_t off = static_cast<size_t>(a - arr);
    return off % kAreaBytes == 0 && off / kAreaBytes < static_cast<size_t>(count) ? static_cast<int>(off / kAreaBytes) : -1;
}

namespace {
JetControls controls_of(const net::AvatarStateMsg& m) {
    JetControls c;
    c.throttle = net::throttle_from_wire(m.throttle);
    c.engines = m.engines;
    c.engine_count = m.engine_count > 8 ? 8 : m.engine_count;
    c.guns = m.guns & 3;
    return c;
}
}  // namespace

// ---- jet animation inputs (JetAnim, v7) ----

namespace {

struct AnimRx {
    net::JetAnimMsg m{};
    bool have = false;
    bool logged = false;
    ULONGLONG at = 0;  // wall ms of the newest
};
AnimRx g_anim[1 + net::kMaxClients];
}  // namespace

void anim_forget(int peer) { g_anim[peer] = AnimRx{}; }  // a rejoining peer's seq starts again

namespace {
uint32_t g_anim_epoch = 0xffffffffu;
bool g_look_logged = false;  // our look was sent once this flight
uint32_t g_look_epoch = 0xffffffffu;
net::JetAnimMsg g_sample{};  // the last inputs read from our jet this flight
bool g_sample_have = false;
constexpr ULONGLONG kAnimFreshMs = 1000;  // older: the avatar falls back to the last AvatarState

void anim_epoch_check() {
    if (g_anim_epoch == sim_player_epoch()) return;
    g_anim_epoch = sim_player_epoch();
    for (auto& a : g_anim) a = AnimRx{};
    for (auto& o : g_head_obj) o = nullptr;
}

void anim_write(void* avatar, const net::JetAnimMsg& m) {
    JetAxes a;
    for (size_t i = 0; i < net::kAnimAxes; ++i) a.v[i] = net::axis_from_wire(m.axis[i]);
    jet_write_axes(avatar, a);
    JetControls c;
    c.throttle = net::throttle_from_wire(m.throttle);
    c.engines = m.engines;
    c.engine_count = m.engine_count;
    c.guns = m.flags & (net::kAnimGun1 | net::kAnimGun2);
    jet_write_controls(avatar, c);
    write_config(static_cast<BYTE*>(avatar), m.config);
}

}  // namespace

bool world_anim_sample(void* player, net::JetAnimMsg* out) {
    if (!player || !out) return false;
    if (g_look_epoch != sim_player_epoch()) {
        g_look_epoch = sim_player_epoch();
        g_look_logged = false;
        g_sample_have = false;
    }
    JetAxes a;
    JetControls c;
    OwnJet j;
    if (!jet_read_axes(player, &a) || !jet_read_controls(player, &c) ||
        !read_own_jet(static_cast<const BYTE*>(player), &j)) {
        if (!g_sample_have) return false;  // the last good inputs go on, rather than a zeroed set
        *out = g_sample;
        return true;
    }
    net::JetAnimMsg m{};
    for (size_t i = 0; i < net::kAnimAxes; ++i) m.axis[i] = net::axis_to_wire(a.v[i]);
    m.throttle = net::throttle_to_wire(c.throttle);
    m.engines = c.engines;
    m.engine_count = c.engine_count;
    m.flags = c.guns & (net::kAnimGun1 | net::kAnimGun2);
    m.config = static_cast<uint16_t>(j.word & net::kAvatarConfigMask);
    float ly = 0, lp = 0;
    if (pilot_look_read(player, &ly, &lp)) {
        m.flags |= net::kAnimLook;
        m.look_yaw = net::look_to_wire(ly, net::kLookYawLimit);
        m.look_pitch = net::look_to_wire(lp, net::kLookPitchLimit);
        if (!g_look_logged) {
            g_look_logged = true;
            LOG("pilot head: our look sent (first: yaw %.1f, pitch %.1f degrees; none while in an external view)",
                ly * 57.29578f, lp * 57.29578f);
        }
    }
    *out = g_sample = m;
    g_sample_have = true;
    static bool logged = false;
    if (!logged) {
        logged = true;
        LOG("world: jet frames carry our animation inputs (first: pitch %d, roll %d, yaw %d /127, throttle %u/255, "
            "config 0x%04x)",
            m.axis[0], m.axis[1], m.axis[2], static_cast<unsigned>(m.throttle), static_cast<unsigned>(m.config));
    }
    return true;
}

void world_frame_apply(const net::JetFrame& f, void* avatar) {
    const net::JetAnimMsg m = net::anim_from_frame(f);
    if (!net::valid_peer_id(m.peer) || (f.flags & net::kFrameNoAnim)) return;
    anim_epoch_check();
    AnimRx& r = g_anim[m.peer];
    if (r.have && !net::seq16_newer(r.m.seq, m.seq)) return;  // late or repeated: unreliable, any order
    r.m = m;
    r.have = true;
    r.at = GetTickCount64();
    if (!avatar) {  // kept: applied by the avatar's refresh once it is taken
        static uint32_t early = 0, early_epoch = 0xffffffffu;
        if (early_epoch != sim_player_epoch()) {
            early_epoch = sim_player_epoch();
            early = 0;
        }
        if (!(early & (1u << m.peer))) {
            early |= 1u << m.peer;
            LOG("world: jet frame of peer %u arrived before its avatar; kept until it is taken",
                static_cast<unsigned>(m.peer));
        }
        return;
    }
    if (avatar == world_player_object()) {
        static uint32_t logged_epoch = 0xffffffffu;
        if (logged_epoch != sim_player_epoch()) {
            logged_epoch = sim_player_epoch();
            LOG("world: ERR jet frame: a peer's inputs target our own jet %p; skipped", avatar);
        }
        return;
    }
    head_bind(m.peer, avatar);
    anim_write(avatar, m);
    if (!r.logged) {
        r.logged = true;
        LOG("world: jet frame of peer %u: first received and applied to its avatar %p (pitch %d, roll %d, yaw %d /127, "
            "throttle %u/255, config 0x%04x)",
            static_cast<unsigned>(m.peer), avatar, m.axis[0], m.axis[1], m.axis[2], static_cast<unsigned>(m.throttle),
            static_cast<unsigned>(m.config));
    }
}

bool world_head_target(const void* obj, float* yaw, float* pitch) {
    if (!obj || g_anim_epoch != sim_player_epoch()) return false;
    for (int p = 0; p <= net::kMaxClients; ++p) {
        if (g_head_obj[p] != obj) continue;
        if (g_head_gen[p] != g_aircraft_generation.load(std::memory_order_acquire)) return false;
        const AnimRx& r = g_anim[p];
        if (!r.have || !pilot_head::look_fresh(GetTickCount64(), r.at, kAnimFreshMs)) return false;
        return pilot_head::target_from_anim(r.m, yaw, pitch);
    }
    return false;
}

namespace {
/// <summary>Sets a peer's avatar radar to the mode, logging when a missile starts or stops counting it as 4.</summary>
int set_avatar_radar(int peer, BYTE* av, uintptr_t ao, uint8_t mode) {
    const int rm = detect_call(av, ao, kDetectSetMode, kRvaAoSetMode, mode);
    AvatarRadar& s = g_aradar[peer];
    const bool was = s.avatar == av && s.mode == 4;
    static uint64_t failed = 0;
    if (rm != 0 && log_milestone(++failed))
        LOG("world: peer %u's avatar: radar mode %u %s (%llu so far)", static_cast<unsigned>(peer),
            static_cast<unsigned>(mode), rm == 1 ? "NOT set (unexpected slot)" : "FAULTED",
            static_cast<unsigned long long>(failed));
    if (rm == 0 && (mode == 4) != was) {
        if (mode == 4)
            LOG("world: peer %u's radar counts as mode 4 for its missile", static_cast<unsigned>(peer));
        else
            LOG("world: peer %u's radar is back to %u", static_cast<unsigned>(peer), static_cast<unsigned>(mode));
    }
    s.avatar = av;
    s.mode = mode;
    return rm;
}

struct AvatarRadarSet {
    int rm = 0, rt = 0, rw = -1;  // the mode, the target and the RWR call (-1: none)
    bool have_target = false;
};

/// <summary>A state's whole radar onto the peer's avatar: the mode first (with the lock's target known, for a missile of
/// the peer on it), then the target.</summary>
AvatarRadarSet apply_avatar_radar(int peer, BYTE* av, const net::AvatarStateMsg& m, bool lock_started) {
    AvatarRadarSet r;
    const uintptr_t ao = g_arx_ao;
    if (!ao) return r;
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    HMODULE omm = GetModuleHandleW(L"ObjectManager.dll");
    SlotTable t{};
    Om om;
    uint32_t tid = 0xffffffffu;
    BYTE* tobj = nullptr;
    int tg = 0;
    const bool aircraft = m.target_kind == static_cast<uint8_t>(net::KeyKind::Aircraft);
    r.have_target = aircraft && sm && omm && read_slot_table(at_rva(sm, kRvaMsn), &t) && read_om(omm, &om) &&
                    read_member_id(t, m.target_a, m.target_b, &tid) && resolve_obj(om, tid, &tobj, &tg) && tg == 1;
    AvatarRadar& s = g_aradar[peer];
    const bool due = net::avatar_rwr_due(m, s.avatar != av, lock_started, s.rwr_due);
    const uint32_t lock = r.have_target ? tid : 0xffffffffu;
    r.rm = set_avatar_radar(peer, av, ao, net::guiding_radar_mode(m.radar_mode, radar_missile_guides(av, lock)));
    s.target = lock;
    s.unresolved = aircraft && !r.have_target;
    s.rwr_due = due && !r.have_target;
    s.retry_at = GetTickCount64() + 1000;
    if (r.have_target) r.rt = detect_call(av, ao, kDetectSetTarget, kRvaAoSetTarget, static_cast<int>(tid));
    if (r.have_target && due && target_alive(tobj)) r.rw = rwr_lock(tobj, av, ao);
    return r;
}

// From the avatar's step. A new avatar gets the whole radar of the last state; else only a missile of the peer that
// started, ended or lost its target changes the mode.
void refresh_avatar_radar(int peer, BYTE* av) {
    if (!g_arx_ao || !g_arx_have[peer] || g_arx_epoch != sim_player_epoch()) return;
    const AvatarRadar& s = g_aradar[peer];
    const net::AvatarStateMsg& m = g_arx[peer];
    if (net::avatar_radar_whole(s.avatar, av, s.unresolved, GetTickCount64(), s.retry_at)) {
        const bool late = s.avatar != av;
        const AvatarRadarSet r = apply_avatar_radar(peer, av, m, false);
        if (late)
            LOG("world: peer %u's radar state applied to its new avatar: mode %u, target %s", static_cast<unsigned>(peer),
                static_cast<unsigned>(m.radar_mode), r.have_target ? "set" : m.target_kind ? "not found here" : "none");
        return;
    }
    const uint8_t mode = net::guiding_radar_mode(m.radar_mode, radar_missile_guides(av, s.target));
    if (mode != s.mode) set_avatar_radar(peer, av, g_arx_ao, mode);
}
}  // namespace

void world_avatar_radar_forget(const void* avatar) {
    for (auto& r : g_aradar)
        if (avatar && r.avatar == avatar) r = {};
}

void world_avatar_refresh(int peer, void* avatar) {
    if (peer < 0 || !net::valid_peer_id(peer) || !avatar) return;
    anim_epoch_check();
    if (avatar != world_player_object()) {
        head_bind(peer, avatar);
        refresh_avatar_radar(peer, static_cast<BYTE*>(avatar));
    }
    const AnimRx& r = g_anim[peer];
    if (r.have && GetTickCount64() - r.at <= kAnimFreshMs) {  // the newest inputs, again after the avatar's update
        anim_write(avatar, r.m);
        return;
    }
    if (!g_arx_have[peer] || g_arx_epoch != sim_player_epoch()) return;
    jet_write_controls(avatar, controls_of(g_arx[peer]));
    write_config(static_cast<BYTE*>(avatar), g_arx[peer].config);
}

void world_avatar_apply(const uint8_t* data, size_t len, void* avatar) {
    if (avatar && avatar == world_player_object()) {
        static uint32_t logged_epoch = 0xffffffffu;
        if (logged_epoch != sim_player_epoch()) {
            logged_epoch = sim_player_epoch();
            LOG("world: ERR avatar: a peer's state targets our own jet %p; skipped", avatar);
        }
        return;
    }
    net::AvatarStateMsg m;
    if (net::decode(data, len, m) != net::Status::Ok || !net::valid_peer_id(m.peer)) return;
    if (g_arx_epoch != sim_player_epoch()) {  // a new flight: nothing applied yet
        g_arx_epoch = sim_player_epoch();
        for (auto& p : g_arx) p = net::AvatarStateMsg{};
        for (bool& h : g_arx_have) h = false;
        for (auto& r : g_aradar) r = {};
        g_arx_ao = module_if(L"AircraftObject.dll", kAoStamp, kAoSize, "AircraftObject.dll");
    }
    if (!avatar) {  // its avatar is not taken yet: kept, and applied by the avatar's refresh once it is
        static uint32_t logged = 0;  // bit per peer, per flight
        static uint32_t logged_epoch = 0xffffffffu;
        if (logged_epoch != sim_player_epoch()) {
            logged_epoch = sim_player_epoch();
            logged = 0;
        }
        if (!(logged & (1u << m.peer))) {
            logged |= 1u << m.peer;
            LOG("world: jet state of peer %u arrived before its avatar; kept until it is taken",
                static_cast<unsigned>(m.peer));
        }
        g_arx[m.peer] = m;
        g_arx_have[m.peer] = true;
        g_aradar[m.peer] = {};
        return;
    }
    net::AvatarStateMsg& prev = g_arx[m.peer];
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    HMODULE omm = GetModuleHandleW(L"ObjectManager.dll");
    const uintptr_t ao = g_arx_ao;
    if (!sm || !omm || !ao) return;
    BYTE* av = static_cast<BYTE*>(avatar);
    write_config(av, m.config);
    const JetWriteResult jw = jet_write_controls(av, controls_of(m));
    if (!g_arx_have[m.peer] || m.engines != prev.engines || m.guns != prev.guns || jw.engines_set ||
        jw.engines_refused)
        LOG("world: jet state of peer %u: throttle %u/255, engines 0x%02x, guns %u%s (%u switched%s)",
            static_cast<unsigned>(m.peer), static_cast<unsigned>(m.throttle), static_cast<unsigned>(m.engines),
            static_cast<unsigned>(m.guns),
            jw.ok ? "" : ", NOT written (input array not readable)", static_cast<unsigned>(std::popcount(jw.engines_set)),
            jw.engines_refused ? ", some engines' class not the one we read" : "");
    const auto [rm, rt, rw, have_target] = apply_avatar_radar(m.peer, av, m, net::avatar_lock_started(prev, m));
    if (m.radar_mode != prev.radar_mode || m.target_a != prev.target_a || m.target_b != prev.target_b)
        LOG("world: jet state of peer %u: radar mode %u%s, target %s (%s%s)", static_cast<unsigned>(m.peer),
            static_cast<unsigned>(m.radar_mode), rm == 0 ? "" : rm == 1 ? " NOT set (unexpected slot)" : " FAULTED",
            have_target ? "set" : m.target_kind ? "not found here" : "none",
            rw < 0 ? "no RWR call" : rw == 0 ? "the target's RWR warned" : rw == 1 ? "RWR refused" : "RWR FAULTED",
            rt == 0 ? "" : ", target slot unexpected");
    prev = m;
    g_arx_have[m.peer] = true;
}

// ---- keys and damage for the hit claims (Phase 5 T3, hit_claims.cpp) ----

namespace {

// The running mission's slot table and object manager. Game thread.
bool world_tables(SlotTable* t, Om* om, uint32_t* player) {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    HMODULE omm = GetModuleHandleW(L"ObjectManager.dll");
    if (!sm || !omm) return false;
    const void* msn = at_rva(sm, kRvaMsn);
    return read_slot_table(msn, t) && read_om(omm, om) && (!player || read_player_obj(msn, player));
}

// The damage interface functions of slots 4..6 per class module (the ones the damage block hooks; network-recon §9.5).
struct DmgModule {
    const wchar_t* name;
    DWORD stamp, size;
    DWORD rva[3];
};
const DmgModule kDmgModules[4] = {
    {L"AircraftObject.dll", kAoStamp, kAoSize, {0x69210, 0x693d0, 0x692f0}},
    {L"GroundObject.dll", kGoStamp, kGoSize, {0x18e60, 0x14780, 0x146a0}},
    {L"GroundMobileObject.dll", kGmStamp, kGmSize, {0x11500, 0xbf70, 0xbe90}},
    {L"NavalObject.dll", kNvStamp, kNvSize, {0x35d0, 0x3700, 0x3660}},
};
uintptr_t g_dmg_base[4] = {};
HMODULE g_dmg_checked[4] = {};

// The function slot `slot` (4..6) of the object's damage interface must be one we read; the hook's trampoline is
// returned when it is hooked, so an applied hit does not run through the damage block and the claims again.
// Game thread.
void* checked_damage_fn(void** vt, int slot) {
    void* f = vt[slot];
    for (int i = 0; i < 4; ++i) {
        HMODULE m = GetModuleHandleW(kDmgModules[i].name);
        if (m != g_dmg_checked[i]) {
            g_dmg_checked[i] = m;
            g_dmg_base[i] = m && is_expected_build(m, kDmgModules[i].stamp, kDmgModules[i].size, "damage interface")
                                ? reinterpret_cast<uintptr_t>(m)
                                : 0;
        }
        if (g_dmg_base[i] && reinterpret_cast<uintptr_t>(f) == g_dmg_base[i] + kDmgModules[i].rva[slot - 4]) {
            void* tramp = g_dmg_orig[i * 3 + (slot - 4)];
            return tramp ? tramp : f;
        }
    }
    return nullptr;
}

}  // namespace

bool world_remote_on() { return g_remote_on.load(std::memory_order_acquire); }

bool world_remote_deferred() { return g_remote_deferred != nullptr; }

int world_destroy_object(void* obj) { return obj ? destroy_copy(static_cast<BYTE*>(obj)) : 1; }

int world_log_kill(void* obj, uint32_t killer, uint32_t weapon) {
    if (!obj) return 1;
    struct K {
        const wchar_t* name;
        DWORD stamp, size, rva;
    };
    static const K kKill[4] = {{L"AircraftObject.dll", kAoStamp, kAoSize, 0x42ac0},
                               {L"GroundObject.dll", kGoStamp, kGoSize, 0x15aa0},
                               {L"GroundMobileObject.dll", kGmStamp, kGmSize, 0xd290},
                               {L"NavalObject.dll", kNvStamp, kNvSize, 0x12620}};
    constexpr size_t kSlotKill = 30;
    uintptr_t fn = 0;
    __try {
        fn = reinterpret_cast<uintptr_t>((*static_cast<void***>(obj))[kSlotKill]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
    bool known = false;
    for (const K& k : kKill) {
        const uintptr_t base = module_if(k.name, k.stamp, k.size, "kill event");
        known = known || (base && fn == base + k.rva);
    }
    if (!known) return 1;
    __try {
        BYTE* o = static_cast<BYTE*>(obj);
        std::memcpy(o + 0x318, &killer, 4);
        std::memcpy(o + 0x31c, &weapon, 4);
        reinterpret_cast<void(__fastcall*)(void*)>(fn)(obj);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

void world_remote_now() {
    void* msn = g_remote_deferred;
    g_remote_deferred = nullptr;
    if (msn) remote_after_start(msn);
}

namespace {
bool world_tables(SlotTable* t, Om* om, uint32_t* player);  // below, with the keys
// Clears REMOTEOBJECT on one aircraft or ground object being handed back to its AI, with the fix-ups of
// network-recon §12.1.3: an aircraft on the ground loses the airborne bit the remote state forced, its ripple timer
// and rounds (+0x8f4, +0x8e6) and its trigger inputs are zeroed. SEH only. 1 cleared, 0 not remote, -1 faulted.
int hand_back_one(BYTE* obj, uint32_t mask, bool aircraft) {
    __try {
        uint32_t f = 0;
        std::memcpy(&f, obj + kObjFlags, 4);
        if (!(f & mask)) return 0;
        if (aircraft) {
            uint32_t state = 0;
            float height = 0, gear = 0, v[3] = {};
            std::memcpy(&state, obj + 0x5f0, 4);
            std::memcpy(&height, obj + 0x620, 4);
            std::memcpy(&gear, obj + 0x2fc, 4);
            std::memcpy(v, obj + kObjVel, sizeof(v));
            const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (copy_on_ground(height, gear, speed)) state &= ~0x800000u;
            std::memcpy(obj + 0x5f0, &state, 4);
            const float zero = 0;
            const int16_t zs = 0;
            std::memcpy(obj + 0x8f4, &zero, 4);
            std::memcpy(obj + 0x8e6, &zs, 2);
            float* in = *reinterpret_cast<float**>(obj + 0x5f8);
            if (in) in[12] = in[13] = in[14] = 0.0f;
        }
        f &= ~mask;
        std::memcpy(obj + kObjFlags, &f, 4);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
}  // namespace

int world_set_remote_all(bool remote) {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    if (!sm) return -1;
    void* msn = at_rva(sm, kRvaMsn);
    if (remote) {
        remote_after_start(msn);
        return g_remote_on.load() ? 1 : -1;
    }
    uint32_t air = 0, ground = 0;
    if (!read_mask(L"AircraftObject.dll", kAoStamp, kAoSize, "AircraftObject.dll", kRvaAoRemoteMask, &air) ||
        !read_mask(L"GroundObject.dll", kGoStamp, kGoSize, "GroundObject.dll", kRvaGoRemoteMask, &ground))
        return -1;
    SlotTable t{};
    Om om;
    uint32_t player = 0xffffffffu;
    if (!world_tables(&t, &om, &player)) return -1;
    g_remote_on = false;  // our world is local again: its damage applies here
    int n = 0;
    for (int i = 0; i < t.count; ++i) {
        SlotRaw s{};
        if (!read_slot(t, i, &s)) break;
        for (int m = 0; m < s.members; ++m) {
            BYTE* obj = nullptr;
            int group = 0;
            if (s.ids[m] == player || !resolve_obj(om, s.ids[m], &obj, &group) || group == 0) continue;
            if (host_drives_object(obj) || client_drives_object(obj)) continue;  // players' avatars stay remote
            n += hand_back_one(obj, group == 1 ? air : ground, group == 1) == 1;
        }
    }
    const BYTE* areas = nullptr;
    int n_areas = 0;
    if (read_areas_head(msn, &areas, &n_areas)) {
        for (int i = 0; i < n_areas; ++i) {
            AreaRaw ar{};
            if (!read_area(areas, i, &ar)) break;
            for (int j = 0; j < ar.n_placed; ++j) {
                PlacedRaw p{};
                if (read_placed(ar, j, &p) && p.obj) n += hand_back_one(static_cast<BYTE*>(const_cast<void*>(p.obj)), ground, false) == 1;
            }
        }
    }
    return n;
}

void world_for_each_object(void (*cb)(uint8_t kind, uint16_t a, uint16_t b, void* obj, void* ctx), void* ctx) {
    SlotTable t{};
    Om om;
    uint32_t player = 0xffffffffu;
    if (!cb || !world_tables(&t, &om, &player)) return;
    for (int i = 0; i < t.count; ++i) {
        SlotRaw s{};
        if (!read_slot(t, i, &s)) break;
        for (int m = 0; m < s.members; ++m) {
            BYTE* obj = nullptr;
            int group = 0;
            if (s.ids[m] == player || !resolve_obj(om, s.ids[m], &obj, &group) || group == 0) continue;
            if (host_drives_object(obj) || client_drives_object(obj)) continue;
            cb(static_cast<uint8_t>(i < t.first_ground ? 1 : 2), static_cast<uint16_t>(i), static_cast<uint16_t>(m), obj, ctx);
        }
    }
}

void world_for_each_base_object(void (*cb)(uint8_t kind, uint16_t a, uint16_t b, void* obj, void* ctx), void* ctx) {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    const BYTE* areas = nullptr;
    int n_areas = 0;
    SlotTable t{};
    Om om;
    if (!cb || !sm || !world_tables(&t, &om, nullptr) || !read_areas_head(at_rva(sm, kRvaMsn), &areas, &n_areas)) return;
    for (int i = 0; i < n_areas; ++i) {
        AreaRaw ar{};
        if (!read_area(areas, i, &ar)) break;
        if (ar.active != 1) continue;
        for (int j = 0; j < ar.n_placed; ++j) {
            PlacedRaw p{};
            BYTE* obj = nullptr;
            int group = 0;
            if (!read_placed(ar, j, &p) || !p.obj || p.id == 0xffffffffu || p.index < 0 || p.index > 0xffff ||
                !resolve_obj(om, p.id, &obj, &group) || group == 0 || obj != p.obj)
                continue;
            cb(static_cast<uint8_t>(net::KeyKind::Placed), static_cast<uint16_t>(i), static_cast<uint16_t>(p.index), obj, ctx);
        }
    }
}

void world_for_each_placed_damage(void (*cb)(uint16_t area, uint16_t index, int damage, void* ctx), void* ctx) {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    const BYTE* areas = nullptr;
    int n_areas = 0;
    if (!cb || !sm || !read_areas_head(at_rva(sm, kRvaMsn), &areas, &n_areas)) return;
    for (int i = 0; i < n_areas; ++i) {
        AreaRaw ar{};
        if (!read_area(areas, i, &ar)) break;
        if (ar.active != 1) continue;
        for (int j = 0; j < ar.n_placed; ++j) {
            PlacedRaw p{};
            int16_t dmg = 0;
            if (read_placed(ar, j, &p) && read_i16(ar.placed[j] + kPlacedDamage, &dmg) && dmg > 0)
                cb(static_cast<uint16_t>(i), static_cast<uint16_t>(p.index), dmg, ctx);
        }
    }
}

int world_raise_placed_damage(uint16_t area, uint16_t index, int damage) {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    if (!sm) return -1;
    BYTE* rec = find_placed(at_rva(sm, kRvaMsn), area, index);
    int16_t here = 0;
    if (!rec || !read_i16(rec + kPlacedDamage, &here)) return -1;
    if (damage > 100) damage = 100;
    if (damage <= here) return 0;
    HMODULE omm = GetModuleHandleW(L"ObjectManager.dll");
    Om om;
    StreamMasks masks[2];
    const bool objects = omm && read_om(omm, &om) && read_stream_masks(masks);
    show_structure(om, objects ? masks : nullptr, area, index, damage, true);
    int16_t after = 0;
    return read_i16(rec + kPlacedDamage, &after) && after > here ? 1 : -1;
}

int world_flight_count() {
    SlotTable t{};
    Om om;
    return world_tables(&t, &om, nullptr) ? t.first_ground : 0;
}

int world_slot_count() {
    SlotTable t{};
    Om om;
    return world_tables(&t, &om, nullptr) ? t.count : 0;
}

int world_first_ground_slot() {
    SlotTable t{};
    Om om;
    return world_tables(&t, &om, nullptr) ? t.first_ground : 0;
}

namespace {
// GroundFormation: the formation's route object (GroundFormationAIClass) is at +0x24, with the index at +0x18, the count
// at +0x14, the finished flag at +0x1c; slot 10 (+0x3590, thiscall(int)) sets the index. The release flag is +0x54 of the
// formation. See lazy-sf2-recon: recon-notes §33.9.
constexpr DWORD kGfStamp = 0x51d2209d, kGfSize = 0x1c000;
constexpr DWORD kRvaGfRouteVtable = 0x1219c, kRvaGfSetIndex = 0x3590;
constexpr size_t kGfRouteFinished = 0x1c, kGfReleased = 0x54;

struct GroundRoute {
    int index = 0, count = 0, finished = 0, released = 0;
};
// 0 ok, 1 not applied (not what we expect, or not forward), 2 faulted.
int ground_route_apply(BYTE* fo, uintptr_t gf, bool set, int value, GroundRoute* r) {
    __try {
        BYTE* ai = *reinterpret_cast<BYTE* const*>(fo + kFormationAi);
        if (!ai || *reinterpret_cast<const uintptr_t*>(ai) != gf + kRvaGfRouteVtable) return 2;
        std::memcpy(&r->index, ai + kAiWaypoint, 4);
        std::memcpy(&r->count, ai + kAiWaypointCount, 4);
        std::memcpy(&r->finished, ai + kGfRouteFinished, 4);
        r->released = *(fo + kGfReleased) != 0;
        if (!set) return 0;
        if (r->finished || value <= r->index || value >= r->count) return 1;
        void* fn = (*reinterpret_cast<void***>(ai))[kAiSetWaypointSlot];
        if (reinterpret_cast<uintptr_t>(fn) != gf + kRvaGfSetIndex) return 2;
        reinterpret_cast<void(__fastcall*)(void*, void*, int)>(fn)(ai, nullptr, value);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}
}  // namespace

bool world_ground_route(int slot, int* index, bool set, int value, int* flags) {
    SlotTable t{};
    Om om;
    if (!world_tables(&t, &om, nullptr) || slot < t.first_ground || slot >= t.count) return false;
    const uintptr_t gf = module_if(L"GroundFormation.dll", kGfStamp, kGfSize, "GroundFormation.dll");
    SlotRaw sr{};
    BYTE* fo = nullptr;
    int fg = 0;
    if (!gf || !read_slot(t, slot, &sr) || sr.formation == 0xffffffffu || !resolve_obj(om, sr.formation, &fo, &fg) || fg != 3) return false;
    GroundRoute r;
    const int rc = ground_route_apply(fo, gf, set, value, &r);
    if (rc == 2) return false;
    *index = r.index;
    if (flags) *flags = (r.released ? 1 : 0) | (r.finished ? 2 : 0);
    return set ? rc == 0 : true;
}

bool world_flight_waypoint(int slot, int* wp, bool set, int value) {
    SlotTable t{};
    Om om;
    if (!world_tables(&t, &om, nullptr) || slot < 0 || slot >= t.first_ground) return false;
    const uintptr_t af = module_if(L"AircraftFormation.dll", kAfStamp, kAfSize, "AircraftFormation.dll");
    SlotRaw sr{};
    BYTE* fo = nullptr;
    int fg = 0, count = 0;
    if (!af || !read_slot(t, slot, &sr) || sr.formation == 0xffffffffu || !resolve_obj(om, sr.formation, &fo, &fg))
        return false;
    BYTE* ai = formation_ai(fo, af);
    if (!ai || !read_waypoint(ai, wp, &count)) return false;
    if (set && value != *wp) return set_waypoint(ai, af, value) == 0;
    return true;
}

namespace {
constexpr DWORD kRvaMsnSetClock = 0xa160;  // MSN slot 19: thiscall(float), writes +0x10
constexpr size_t kMsnClock = 0x10, kMsnClock2 = 0x14, kMsnSetClockSlot = 19;
uintptr_t sm_base_checked() {
    static HMODULE seen = nullptr;
    static uintptr_t base = 0;
    HMODULE m = GetModuleHandleW(L"SingleMission.dll");
    if (m != seen) {
        seen = m;
        base = m && is_expected_build(m, kSmStamp, kSmSize, "SingleMission.dll (clock)") ? reinterpret_cast<uintptr_t>(m) : 0;
    }
    return base;
}
}  // namespace

bool world_mission_clock(float* t10, float* t14) {
    const uintptr_t sm = sm_base_checked();
    if (!sm) return false;
    __try {
        const BYTE* msn = reinterpret_cast<const BYTE*>(sm + kRvaMsn);
        if (*reinterpret_cast<const uintptr_t*>(msn) != sm + kRvaMsnVtable) return false;
        std::memcpy(t10, msn + kMsnClock, 4);
        std::memcpy(t14, msn + kMsnClock2, 4);
        return std::isfinite(*t10) && std::isfinite(*t14);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int world_set_mission_clock(float t10, float t14) {
    const uintptr_t sm = sm_base_checked();
    if (!sm || !std::isfinite(t10) || !std::isfinite(t14)) return 1;
    __try {
        BYTE* msn = reinterpret_cast<BYTE*>(sm + kRvaMsn);
        void** vt = *reinterpret_cast<void***>(msn);
        if (reinterpret_cast<uintptr_t>(vt) != sm + kRvaMsnVtable ||
            reinterpret_cast<uintptr_t>(vt[kMsnSetClockSlot]) != sm + kRvaMsnSetClock)
            return 1;
        reinterpret_cast<void(__fastcall*)(void*, void*, float)>(vt[kMsnSetClockSlot])(msn, nullptr, t10);
        std::memcpy(msn + kMsnClock2, &t14, 4);  // the second clock has no setter
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}
uint32_t world_remote_mask() { return g_mask_air.load(std::memory_order_relaxed); }
uint32_t world_remote_mask_ground() { return g_mask_ground.load(std::memory_order_relaxed); }

bool world_key_of_object(uint32_t id, uint8_t* kind, uint16_t* a, uint16_t* b) {
    SlotTable t{};
    Om om;
    if (id == 0xffffffffu || !world_tables(&t, &om, nullptr)) return false;
    for (int i = 0; i < t.count; ++i) {
        SlotRaw s{};
        if (!read_slot(t, i, &s)) return false;
        for (int m = 0; m < s.members; ++m)
            if (s.ids[m] == id) {
                *kind = static_cast<uint8_t>(i < t.first_ground ? net::KeyKind::Aircraft : net::KeyKind::Ground);
                *a = static_cast<uint16_t>(i);
                *b = static_cast<uint16_t>(m);
                return true;
            }
    }
    uint16_t area = 0, index = 0;
    uint32_t now = 0;
    BYTE* obj = nullptr;
    if (!g_placed.find(id, &area, &index) || !placed_object(om, area, index, &now, &obj) || now != id) return false;
    *a = area;
    *b = index;
    *kind = static_cast<uint8_t>(net::KeyKind::Placed);
    return true;
}

bool world_key_of_dead(uint32_t id, uint8_t* kind, uint16_t* a, uint16_t* b) {
    if (world_key_of_object(id, kind, a, b)) return true;  // the slot table keeps the dead members' ids
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    uint16_t area = 0, index = 0;
    if (!sm || id == 0xffffffffu || !g_placed.find(id, &area, &index)) return false;
    const BYTE* rec = find_placed(at_rva(sm, kRvaMsn), area, index);
    uint32_t now = 0;
    const void* obj = nullptr;
    if (!rec || !read_placed_object(rec, &now, &obj) || now != id) return false;
    *a = area;
    *b = index;
    *kind = static_cast<uint8_t>(net::KeyKind::Placed);
    return true;
}

uint32_t world_id_of_key(uint8_t kind, uint16_t a, uint16_t b, double pos[3]) {
    constexpr uint32_t none = 0xffffffffu;
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    if (!sm) return none;
    const void* msn = at_rva(sm, kRvaMsn);
    if (kind == static_cast<uint8_t>(net::KeyKind::Placed)) {
        const BYTE* areas = nullptr;
        int n_areas = 0, place = 0;
        AreaRaw ar{};
        PlacedRaw p{};
        if (!find_placed(msn, a, b, &place) || !read_areas_head(msn, &areas, &n_areas) || !read_area(areas, a, &ar) ||
            !read_placed(ar, place, &p))
            return none;
        pos[0] = ar.pos[0] + p.off[0];
        pos[1] = ar.pos[1] + p.off[1];
        return p.id;
    }
    SlotTable t{};
    Om om;
    uint32_t id = none, at = 0;
    SlotRaw s{};
    if ((kind != 1 && kind != 2) || !world_tables(&t, &om, nullptr) || a >= t.count || (kind == 1) != (a < t.first_ground) ||
        !read_slot(t, a, &s) || b >= s.members || !read_member_id(t, a, b, &id))
        return none;
    BYTE* obj = nullptr;
    int group = 0;
    bool alive = false;
    double here[3];
    if (resolve_obj(om, id, &obj, &group) && group != 0 && world_object_state(obj, here, &at, &alive))
        std::memcpy(pos, here, sizeof(here));
    return id;
}

bool world_has_structure(uint16_t area, uint16_t place, double pos[3]) {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    const BYTE* areas = nullptr;
    int n_areas = 0;
    AreaRaw ar{};
    PlacedRaw p{};
    if (!sm || !read_areas_head(at_rva(sm, kRvaMsn), &areas, &n_areas) || area >= n_areas || !read_area(areas, area, &ar) ||
        place >= ar.n_placed || !read_placed(ar, place, &p))
        return false;
    pos[0] = ar.pos[0] + p.off[0];
    pos[1] = ar.pos[1] + p.off[1];
    return true;
}

uint32_t world_seat_id(int seat) {
    HMODULE sm = GetModuleHandleW(L"SingleMission.dll");
    net::Seat st;
    PlayerFlight f{};
    SlotTable t{};
    uint32_t id = 0;
    if (!sm || seat < 0 || !net::seat_from_byte(net::seat_wire(seat), &st)) return 0xffffffffu;
    const void* msn = at_rva(sm, kRvaMsn);
    return read_flight_at(msn, st.flight, &f) && st.member < f.members && read_slot_table(msn, &t) &&
                   read_member_id(t, f.slot, st.member, &id)
               ? id
               : 0xffffffffu;
}

void* world_object_of_key(uint8_t kind, uint16_t a, uint16_t b, uint32_t* id_out) {
    SlotTable t{};
    Om om;
    const bool placed = kind == static_cast<uint8_t>(net::KeyKind::Placed);
    if ((kind != 1 && kind != 2 && !placed) || !world_tables(&t, &om, nullptr)) return nullptr;
    if (placed) {  // a = area index, b = structure index
        uint32_t id = 0;
        BYTE* obj = nullptr;
        if (!placed_object(om, a, b, &id, &obj)) return nullptr;
        if (id_out) *id_out = id;
        return obj;
    }
    if (a >= t.count || (kind == 1) != (a < t.first_ground)) return nullptr;
    SlotRaw s{};
    uint32_t id = 0;
    BYTE* obj = nullptr;
    int group = 0;
    if (!read_slot(t, a, &s) || b >= s.members || !read_member_id(t, a, b, &id) || !resolve_obj(om, id, &obj, &group) ||
        group == 0)
        return nullptr;
    if (id_out) *id_out = id;
    return obj;
}

void* world_object_of_id(uint32_t id) {
    SlotTable t{};
    Om om;
    BYTE* obj = nullptr;
    int group = 0;
    return id != 0xffffffffu && world_tables(&t, &om, nullptr) && resolve_obj(om, id, &obj, &group) && group != 0 ? obj : nullptr;
}

void* world_player_object() {
    SlotTable t{};
    Om om;
    uint32_t player = 0xffffffffu;
    BYTE* obj = nullptr;
    int group = 0;
    return world_tables(&t, &om, &player) && resolve_obj(om, player, &obj, &group) && group == 1 ? obj : nullptr;
}

uint32_t world_player_id() {
    SlotTable t{};
    Om om;
    uint32_t player = 0xffffffffu;
    return world_tables(&t, &om, &player) ? player : 0xffffffffu;
}

bool world_read_awake(WorldAwake* out) {
    StreamMasks m[2];
    if (!read_stream_masks(m)) return false;
    for (int i = 0; i < 2; ++i) out->awake[i] = m[i].awake, out->asleep[i] = m[i].asleep;
    return true;
}

bool world_object_awake(const WorldAwake& w, const void* obj, bool aircraft) {
    const int i = aircraft ? 0 : 1;
    uint32_t f = 0;
    return read_flags(static_cast<const BYTE*>(obj), &f) && (f & w.awake[i]) && !(f & w.asleep[i]);
}

bool world_object_state(const void* obj, double pos[3], uint32_t* id, bool* alive) {
    __try {
        const BYTE* o = static_cast<const BYTE*>(obj);
        std::memcpy(pos, o + kObjPos, 3 * sizeof(double));
        std::memcpy(id, o + kObjId, 4);
        int level = 0;
        std::memcpy(&level, o + kObjDamage, 4);
        *alive = level < kDestroyedLevel;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool world_object_motion(const void* obj, double pos[3], float vel[3]) {
    __try {
        const BYTE* o = static_cast<const BYTE*>(obj);
        std::memcpy(pos, o + kObjPos, 3 * sizeof(double));
        std::memcpy(vel, o + kObjVel, 3 * sizeof(float));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int world_damage_call(void* obj, int slot, const uint32_t* args) {
    if (!obj || slot < 4 || slot > 6) return 1;
    __try {
        BYTE* iface = static_cast<BYTE*>(obj) + kDamageIface;
        void* f = checked_damage_fn(*reinterpret_cast<void***>(iface), slot);
        if (!f) return 1;
        if (slot == 4)
            reinterpret_cast<Dmg5_t>(f)(iface, nullptr, args[0], args[1], args[2], args[3], args[4]);
        else if (slot == 5)
            reinterpret_cast<Dmg8_t>(f)(iface, nullptr, args[0], args[1], args[2], args[3], args[4], args[5], args[6],
                                        args[7]);
        else
            reinterpret_cast<Dmg6_t>(f)(iface, nullptr, args[0], args[1], args[2], args[3], args[4], args[5]);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

namespace {

// ---- hook installation, per image ----

// Hooks a freshly loaded image once. The DLLs can be unloaded and loaded again, so each new image is re-hooked.
void hook_image(const wchar_t* name, const char* label, DWORD stamp, DWORD size, const HookDef* defs, size_t n,
                HMODULE& current, HMODULE& bad, const char* off = "the world tooling stays off for it") {
    HMODULE m = GetModuleHandleW(name);
    if (!m || m == bad) return;
    if (m == current && *static_cast<const BYTE*>(at_rva(m, defs[0].rva)) == 0xE9) return;
    AcquireSRWLockExclusive(&g_hook_lock);
    if (!(m == current && *static_cast<const BYTE*>(at_rva(m, defs[0].rva)) == 0xE9) && m != bad) {
        if (!is_expected_build(m, stamp, size, label)) {
            bad = m;
            LOG("world: %s not hooked; %s", label, off);
        } else {
            // Entries left by an earlier image at this base: removing them restores identical bytes (same build).
            for (size_t i = 0; i < n; ++i) mp_hook_remove(name, m, at_rva(m, defs[i].rva));
            bool all = true;
            for (size_t i = 0; i < n; ++i) all = prologue_ok(m, defs[i]) && all;
            if (all) {
                for (size_t i = 0; i < n; ++i)
                    mp_hook_create(name, m, at_rva(m, defs[i].rva), defs[i].detour, defs[i].original, defs[i].what);
            } else {
                bad = m;
                LOG("world: %s not hooked (prologue check); %s", label, off);
            }
            current = m;
        }
    }
    ReleaseSRWLockExclusive(&g_hook_lock);
}

}  // namespace

void install_save_load();

void world_install() {
    if (!probe_output_dir()) {
        if (env_set(L"LAZYSF2_WORLD_SAVE") || env_set(L"LAZYSF2_WORLD_LOAD") || env_set(L"LAZYSF2_WORLD_SEAT") ||
            env_set(L"LAZYSF2_WORLD_REMOTE"))
            LOG("world: off (LAZYSF2_WORLD_* need LAZYSF2_PROBE_DIR)");
        return;
    }
    wchar_t seat[16] = {};
    if (GetEnvironmentVariableW(L"LAZYSF2_WORLD_SEAT", seat, 16) > 0) {
        g_seat = parse_seat(seat);
        g_seat_from_env = g_seat >= 0;
        if (g_seat < 0)
            LOG("world: LAZYSF2_WORLD_SEAT is not a seat 1..254 (flight * 4 + member); stock seat");
        else
            LOG("world: seat mode: the player takes seat %d (member %d of flight %d) in single missions", g_seat,
                g_seat % net::kSeatMembers, g_seat / net::kSeatMembers);
    }
    if (env_set(L"LAZYSF2_WORLD_REMOTE")) {
        g_remote = true;
        LOG("world: remote mode: after each single mission start every object but the player's is made REMOTEOBJECT, "
            "and local damage to REMOTEOBJECT objects is blocked");
    }
    install_save_load();
}

void install_save_load() {
    const bool save = env_set(L"LAZYSF2_WORLD_SAVE");
    wchar_t load[MAX_PATH] = {};
    const DWORD ln = GetEnvironmentVariableW(L"LAZYSF2_WORLD_LOAD", load, MAX_PATH);
    if (!save && ln == 0) return;
    if (save && ln > 0) {
        LOG("world: off (LAZYSF2_WORLD_SAVE and LAZYSF2_WORLD_LOAD are both set)");
        return;
    }
    wchar_t seed[16] = {};
    if (GetEnvironmentVariableW(L"LAZYSF2_WORLD_SEED", seed, 16) > 0) {
        wchar_t* end = nullptr;
        const unsigned long v = std::wcstoul(seed, &end, 10);
        if (end && !*end && v <= 0x7fffffffUL) {
            g_seed_from_env = true;
            g_env_seed = static_cast<uint32_t>(v);
        } else {
            LOG("world: LAZYSF2_WORLD_SEED is not a number 0..2147483647; a random seed is used");
        }
    }
    if (save) {
        g_mode = Mode::Save;
        LOG("world: save mode: each New-page Accept saves the mission to %ls\\world_NNN.msn and runs from it (seed %s)",
            probe_output_dir(), g_seed_from_env ? "from LAZYSF2_WORLD_SEED" : "random");
        return;
    }
    wchar_t full[MAX_PATH] = {};
    const DWORD fn = ln < MAX_PATH ? GetFullPathNameW(load, MAX_PATH, full, nullptr) : 0;
    if (fn == 0 || fn >= MAX_PATH) {
        LOG("world: off (LAZYSF2_WORLD_LOAD is not a usable path)");
        return;
    }
    g_load_path = full;
    g_mode = Mode::Load;
    LOG("world: load mode: each New-page Accept loads %ls with its sidecar's seed and options", full);
}

namespace {
void fetch_log(const char* line) { LOG("%s", line); }

void start_fetch() {
    if (g_fetch_claimed.exchange(true)) return;  // another caller made it
    char host[64] = {};
    uint16_t port = 0;
    net::MissionFetch* f = new (std::nothrow) net::MissionFetch;
    if (f && g_lobby_hash) f->enable_lobby(g_lobby_callsign, g_lobby_hash);  // a lobby session: 1 s rounds
    net::AuthClient auth;
    if (!f || !client_connect_target(host, sizeof(host), &port) || !client_auth(&auth) ||
        !f->start(host, port, g_tag, auth, fetch_log, g_lobby_hash ? 1000 : 5000))
        LOG("world: join: could not start the mission fetch");
    std::atomic_ref<net::MissionFetch*>(g_fetch).store(f, std::memory_order_release);  // other threads see it started, never half made
}

uint32_t new_tag() {
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    return (static_cast<uint32_t>(qpc.QuadPart) ^ static_cast<uint32_t>(qpc.QuadPart >> 32) ^
            (GetCurrentProcessId() << 12)) | 1u;  // never 0
}
}  // namespace

bool g_inventory_sent = false;  // join: the inventory was handed to this session's fetch

bool world_session_begin(bool host, const std::wstring& dir, const char* callsign, uint32_t content_hash) {
    if (g_mode != Mode::Off || g_join || g_remote || g_seat >= 0) {
        LOG("world: a session is already configured (LAZYSF2_WORLD_* or an earlier session); not changed");
        return false;
    }
    g_session_dir = dir;
    g_seed_from_env = false;
    g_inventory_sent = false;
    gen_inventory_start();  // once per game run, on a worker: the shared-content generator needs every PC's
    g_load_path.clear();
    g_fetched_id = g_flying_id = 0;
    reset_world_end();
    g_fetched_flights.clear();
    g_fetched_flights_id = 0;
    g_host_seat = 0;
    if (host) {
        g_mode = Mode::Save;
        LOG("world: session: each New- or Load-page Accept saves the mission to %ls and serves it", dir.c_str());
    } else {
        g_menu_tid.store(GetCurrentThreadId());  // the only thread that starts this session's fetch
        g_join = true;
        g_tag = new_tag();
        std::snprintf(g_lobby_callsign, sizeof(g_lobby_callsign), "%s", callsign ? callsign : "");
        g_lobby_hash = content_hash;
        g_mode = Mode::Load;
        g_seat = content_hash ? -1 : 1;  // a lobby pilot has no seat until the host's book gives one
        g_remote = true;
        start_fetch();
        LOG("world: session: the host's mission is fetched in menus and flown at the next Accept");
    }
    world_on_modules_loaded();  // hooks the images already loaded for what this mode needs
    return true;
}

void world_session_end() {
    if (net::MissionFetch* f = std::atomic_ref<net::MissionFetch*>(g_fetch).exchange(nullptr, std::memory_order_acq_rel)) {
        // Off the menu thread: the fetch tells the host this pilot left (the host drops its row at once), then stops
        // and joins its thread, which never waits for the resolver. A fetch cannot be restarted, so the next session
        // makes a new one.
        // The thread holds its own reference to this DLL (module_thread.h).
        if (!module_thread::start([f] {
                f->leave(600);
                delete f;
            }))
            delete f;
    }
    g_fetch_claimed.store(false);
    AcquireSRWLockExclusive(&g_lock);
    g_armed = Armed{};  // an Accept in the session that was never flown: its seed and files do not reach a later mission
    ReleaseSRWLockExclusive(&g_lock);
    g_remote_deferred = nullptr;
    g_world_host = false;
    g_published_id = 0;
    g_published_theatre.clear();
    g_published_clock = -1;
    g_mode = Mode::Off;
    g_join = false;
    g_remote = false;
    g_remote_on = false;  // our world is local again (as after a handover takeover)
    g_seat = -1;
    g_seat_fail.clear();
    g_tag = 0;
    g_load_path.clear();
    g_fetched_id = g_flying_id = 0;
    reset_world_end();
    g_fetched_flights.clear();
    g_fetched_flights_id = 0;
    g_content_id = 0;
    g_content_diff.clear();
    g_content_failed_id = 0;
    g_content_fail.clear();
    g_content_sidecar.clear();
    g_armed_shared.clear();
    g_host_shared = SharedTypes{};
    gen_filter_clear();
    g_session_dir.clear();
    g_lobby_hash = 0;
    world_set_own_seat(-1);
    loadout_session_end();
    route_session_end();
    brief_map_close();
    LOG("world: session ended; Single Mission is stock again");
}

void world_free_streams() {
    delete g_hs;  // game thread; the session is over (world_session_end), nothing reads them
    delete g_cs;
    g_hs = nullptr;
    g_cs = nullptr;
}

uint32_t world_client_tag() { return g_join ? g_tag : 0; }

bool world_host_reload_routes(const char* why) {
    route_host_lineup();  // pilots may have taken seats since the mission was published
    Ctx c{};
    return net_session_role() == NetRole::Host && resolve(&c, "host route reload") && host_reload_routes(c, why);
}

bool world_loadout_send(const net::AircraftLoadout& m) {
    if (!g_join || !g_fetch) return false;
    g_fetch->send_loadout(m);
    return true;
}
bool world_loadouts(uint32_t after, std::vector<net::AircraftLoadout>* out, uint32_t* mission, uint32_t* seq) {
    if (!g_join || !g_fetch) return false;
    *out = g_fetch->loadouts_after(after, mission, seq);
    return true;
}
bool world_route_send(const net::RouteEdit& m) { return g_join && g_fetch && g_fetch->send_route(m); }
bool world_routes(uint32_t after, std::vector<net::RouteEdit>* out, uint32_t* mission, uint32_t* seq) {
    if (!g_join || !g_fetch) return false;
    *out = g_fetch->routes_after(after, mission, seq);
    return true;
}
bool world_route_refusal(net::RouteResult* result, uint32_t* base_seq) {
    return g_join && g_fetch && g_fetch->route_refusal(result, base_seq);
}
int world_own_seat() { return g_seat; }

bool world_fetch_wrong_password() { return g_fetch && g_fetch->wrong_password(); }
uint8_t world_fetch_host_version() { return g_fetch ? g_fetch->host_version() : 0; }

uint32_t world_lobby_hash() { return g_lobby_hash; }

ContentCheck world_lobby_content(uint32_t mission_id, std::string* text) {
    if (!g_join || !mission_id) return ContentCheck::Pending;
    // A newer mission has arrived: take it now (files written, its content checked), not at the briefing.
    if (g_fetch && g_content_id != mission_id && g_fetch->has_fresh()) take_fetched_mission();
    if (g_content_id == mission_id && g_content_diff.size() == 1 && g_content_diff[0] == kContentNotReady) {
        g_content_diff = content_check_here(g_content_sidecar);  // this PC's type list may be ready now
        if (g_content_diff.size() == 1 && g_content_diff[0] == kContentNotReady) return ContentCheck::Pending;
        LOG("world: join: content check of mission 0x%08lx done: %s", static_cast<unsigned long>(mission_id),
            g_content_diff.empty() ? "this PC has everything it uses" : g_content_diff.c_str());
    }
    if (g_content_id == mission_id) {
        *text = g_content_diff;
        return g_content_diff.empty() ? ContentCheck::Passed : ContentCheck::Lacks;
    }
    if (g_content_failed_id == mission_id) {
        *text = g_content_fail;
        static ULONGLONG next = 0;  // ask again, at most every 5 s
        const ULONGLONG now = GetTickCount64();
        if (g_fetch && now >= next) {
            next = now + 5000;
            LOG("world: join: asking the host for mission 0x%08lx again (%s)", static_cast<unsigned long>(mission_id),
                g_content_fail.c_str());
            g_fetch->refetch();
        }
        return ContentCheck::Failed;
    }
    return ContentCheck::Pending;
}

bool world_lobby_roster(net::LobbyRosterMsg* out, uint32_t* rtt_ms, uint64_t* age_ms) {
    if (g_join && g_fetch && !g_inventory_sent) {
        std::vector<ContentEntry> inv;
        if (gen_inventory(&inv, nullptr)) {
            g_inventory_sent = true;
            std::vector<net::InventoryEntry> wire;
            for (const auto& e : inv) {
                if (e.name.size() >= sizeof(net::InventoryEntry::name)) continue;  // too long for the wire: not offered
                net::InventoryEntry w{};
                w.kind = static_cast<uint8_t>(e.kind);
                w.hash = e.hash;
                std::memcpy(w.name, e.name.c_str(), e.name.size());
                wire.push_back(w);
            }
            g_fetch->set_inventory(std::move(wire));
        }
    }
    return g_fetch && g_fetch->roster(out, rtt_ms, age_ms);
}
void world_lobby_ready(bool ready, uint32_t mission_id) {
    if (g_fetch) g_fetch->set_ready(ready, mission_id);
}
void world_lobby_briefing(bool briefing) {
    if (g_fetch) g_fetch->set_briefing(briefing);
}
bool world_lobby_wish_answer(int* seat, uint8_t* result) { return g_fetch && g_fetch->wish_answer(seat, result); }
void world_lobby_want_seat(int seat) {
    if (g_fetch) g_fetch->want_seat(seat);
}

bool world_host_armed() {
    AcquireSRWLockShared(&g_lock);
    const bool armed = g_mode == Mode::Save && g_armed.on;
    ReleaseSRWLockShared(&g_lock);
    return armed;
}

std::string world_host_mission_theatre() {
    AcquireSRWLockShared(&g_lock);
    std::string t = g_mode == Mode::Save && g_armed.on ? g_armed.sidecar.theatre : std::string();
    ReleaseSRWLockShared(&g_lock);
    return t.empty() && g_published_id ? g_published_theatre : t;
}

int world_mission_clock() {
    WorldSidecar s;
    if (g_join) {
        std::string err;
        if (g_content_sidecar.empty() || !parse_sidecar(g_content_sidecar, &s, &err)) return -1;
    } else {
        AcquireSRWLockShared(&g_lock);
        const bool armed = g_mode == Mode::Save && g_armed.on;
        if (armed) s = g_armed.sidecar;
        ReleaseSRWLockShared(&g_lock);
        if (!armed) return g_published_id ? g_published_clock : -1;  // after a flight the armed mission is gone
    }
    return s.hour * 3600 + s.minute * 60 + s.second;
}

int world_lobby_fetched(std::string* theatre) {
    if (!g_join) return 3;
    take_fetched_mission();
    if (g_load_path.empty()) return 1;
    std::string text, err;
    WorldSidecar s;
    if (!read_text(world_companion_path(g_load_path, L".sidecar.txt"), &text) || !parse_sidecar(text, &s, &err) ||
        s.theatre.empty())
        return 3;
    *theatre = s.theatre;
    return theatre_installed(s.theatre) ? 0 : 2;
}

bool world_lobby_flights(uint32_t mission_id, std::vector<net::SeatFlight>* out) {
    if (!mission_id) return false;
    if (g_join) {
        if (g_fetch && g_fetched_flights_id != mission_id && g_fetch->has_fresh()) take_fetched_mission();  // it may have arrived since the last look
        if (g_fetched_flights_id != mission_id) return false;
        *out = g_fetched_flights;
        return true;
    }
    if (g_published_id != mission_id) return false;
    *out = g_seat_flights;
    return true;
}

uint32_t world_lobby_fetched_id() { return g_load_path.empty() ? 0 : g_fetched_id; }

bool world_lobby_load() {
    Ctx c{};
    if (!g_join || g_load_path.empty() || !resolve(&c, "lobby briefing")) return false;
    loadout_moment("before the mission is loaded again");  // the load puts every aircraft's stores back to the file's
    accept_load(c, nullptr, false);  // the theatre is selected already (no New page here)
    apply_lobby_seat();               // the seat this pilot picked in the lobby, after any new offer's
    AcquireSRWLockExclusive(&g_lock);
    const bool armed = g_armed.on && g_armed.msn == c.msn && g_armed.msn_path == g_load_path;
    ReleaseSRWLockExclusive(&g_lock);
    if (armed) loadout_loaded(g_fetched_id);  // the shared edits go onto the freshly loaded aircraft
    return armed;
}

void world_set_own_seat(int seat) {
    if (g_join || g_seat_from_env) return;  // a joined client's seat comes from the host's mission offer
    const int v = seat >= 0 && seat < net::kNoSeat ? seat : -1;
    if (v == g_seat) return;
    g_seat = v;
    if (v < 0)
        LOG("world: this PC's pilot flies the mission's own seat");
    else
        LOG("world: this PC's pilot flies seat %d (flight %d, member %d)", v, v / net::kSeatMembers, v % net::kSeatMembers);
    if (v >= 0) world_on_modules_loaded();  // the seat hook (SingleMission slot 32)
}
bool world_fetch_host_unknown() { return g_fetch && g_fetch->host_unknown(); }

bool world_seat_failed() { return !g_seat_fail.empty(); }
bool world_take_seat_failure(std::string* text) {
    if (g_seat_fail.empty() || g_seat_fail_shown) return false;
    g_seat_fail_shown = true;
    *text = g_seat_fail;
    return true;
}

bool world_client_welcome(uint32_t mission_id, uint8_t seat, uint8_t host_seat) {
    if (!g_join) return true;
    if (!g_seat_fail.empty()) {
        LOG("world: join: our seat could not be taken this flight; leaving (Bye 8)");
        return false;
    }
    if (g_join_no_theatre) {
        LOG("world: join: the host's mission is in a theatre this PC does not have; leaving (Bye 8). Install the "
            "theatre to join this mission");
        return false;
    }
    if (g_flying_id == 0 || mission_id != g_flying_id) {
        LOG("world: join: the host flies mission 0x%08lx and we fly %s0x%08lx; leaving (Bye 8)",
            static_cast<unsigned long>(mission_id), g_flying_id ? "" : "a generated mission, not ",
            static_cast<unsigned long>(g_flying_id));
        return false;
    }
    if (seat != net::kNoSeat && static_cast<int>(seat) != g_seat) {
        if (g_lobby_hash) {  // the lobby's seats are fixed at Launch: another seat would put two pilots in one jet
            LOG("world: join: the host's Welcome gives seat %u and we fly %d; leaving (Bye 8)", static_cast<unsigned>(seat),
                g_seat);
            return false;
        }
        LOG("world: join: WARNING the host's Welcome gives seat %u, we fly %d", static_cast<unsigned>(seat), g_seat);
    }
    if (host_seat != net::kNoSeat) g_host_seat = host_seat;
    if (g_hand_pending && !g_world_ended) {  // a hand-back was wanted but never done: the world is still remote
        g_hand_pending = false;
        g_hand_kind = net::client_logic::HandBack::None;
    } else if (g_world_ended) {
        if (net::client_logic::rewelcome_remote_again(g_hand_kind, g_world_ended)) {
            const int r = world_set_remote_all(true);
            if (r > 0) {  // the host's late-join snapshot resyncs us, as before the hand-back
                g_world_ended = false;
                g_hand_pending = false;
                g_hand_kind = net::client_logic::HandBack::None;
                LOG("world: join: welcomed again into the host's flight; the world is remote again");
            } else {
                LOG("world: join: welcomed again into the host's flight, but the world could not be made remote; we fly on alone");
            }
        } else {
            LOG("world: join: welcomed again after the host left the flight; the world stays ours");
        }
    }
    LOG("world: join: welcomed into mission 0x%08lx; we fly seat %d, the host seat %d",
        static_cast<unsigned long>(mission_id), g_seat, g_host_seat);
    return true;
}

void world_client_session_end() {
    if (!g_join) return;
    // The fetch keeps polling the host: the next Accept flies the host's current mission, or none if it changed
    // and has not arrived yet.
    LOG("world: join: the session ended; the next Accept flies the host's current mission");
}

void world_on_modules_loaded() {
    // Modules load on any thread (also loader threads): a lobby session starts its fetch in world_session_begin, on the
    // menu thread; only the developer join (LAZYSF2_WORLD_JOIN, no session, no menu thread known) starts it here.
    if (g_join && !g_fetch_claimed.load()) {
        const DWORD menu = g_menu_tid.load();
        if (menu == GetCurrentThreadId() || menu == 0) start_fetch();
    }
    if (g_mode == Mode::Off && g_seat < 0 && !g_remote) return;
    static const HookDef kSms[] = {
        {kRvaNewEvent, reinterpret_cast<void*>(&h_NewEvent), reinterpret_cast<void**>(&o_NewEvent),
         "world: SingleMissionScreen New page events", {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08}, 6},
        {kRvaLoadEvent, reinterpret_cast<void*>(&h_LoadEvent), reinterpret_cast<void**>(&o_LoadEvent),
         "world: SingleMissionScreen Load page events", {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x81, 0xec, 0x10}, 9},
    };
    static const HookDef kMe[] = {
        {kRvaEditorSave, reinterpret_cast<void*>(&h_EditorSave), reinterpret_cast<void**>(&o_EditorSave),
         "world: Mission Editor save (Accept shares the edited mission)", {0x55, 0x8b, 0xec, 0x8b, 0x15}, 5},
    };
    static const HookDef kSmAll[] = {
        {kRvaSlot32, reinterpret_cast<void*>(&h_Slot32), reinterpret_cast<void**>(&o_Slot32),
         "world: SingleMission MSN slot 32", {0x55, 0x8b, 0xec, 0x81, 0xec, 0xe4, 0x03, 0x00, 0x00}, 9},
        {kRvaStart, reinterpret_cast<void*>(&h_Start), reinterpret_cast<void**>(&o_Start),
         "world: SingleMission mission start", {0x55, 0x8b, 0xec, 0x81, 0xec, 0x34, 0x02, 0x00, 0x00}, 9},
        {kRvaIniGetInt, reinterpret_cast<void*>(&h_IniGetInt), reinterpret_cast<void**>(&o_IniGetInt),
         "world: SingleMission ini int getter", {0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x53}, 7},
        {kRvaChance, reinterpret_cast<void*>(&h_Chance), reinterpret_cast<void**>(&o_Chance),
         "world: SingleMission spawn chance (keyed spawn draws)", {0x55, 0x8b, 0xec, 0x56, 0x8b, 0x75, 0x08, 0x83, 0xfe}, 9},
        {kRvaPlacedSetup, reinterpret_cast<void*>(&h_PlacedSetup), reinterpret_cast<void**>(&o_PlacedSetup),
         "world: SingleMission placed record setup (keyed spawn draws)", {0x55, 0x8b, 0xec, 0xd9, 0xe8, 0x81, 0xec, 0x74, 0x01}, 9},
        {kRvaHelpSetup, reinterpret_cast<void*>(&h_HelpSetup), reinterpret_cast<void**>(&o_HelpSetup),
         "world: SingleMission help flight setup (keyed spawn draws)", {0x56, 0x57, 0x8b, 0xf1, 0x8d, 0xbe, 0x00, 0x81, 0x00}, 9},
        {kRvaPlayerCalls, reinterpret_cast<void*>(&h_PlayerCalls), reinterpret_cast<void**>(&o_PlayerCalls),
         "world: SingleMission player flight calls setup (keyed spawn draws)", {0x55, 0x8b, 0xec, 0x83, 0xec, 0x14, 0x53, 0x56, 0x57}, 9},
    };
    // Only what the switches need: slot 32 for the seat and the remote pass; the start, the getter and the keyed
    // spawn draws for save/load.
    const bool slot32 = g_seat >= 0 || g_remote || g_mode != Mode::Off;
    const HookDef* sm_defs = slot32 ? kSmAll : kSmAll + 1;
    const size_t sm_n = (slot32 ? 1 : 0) + (g_mode != Mode::Off ? 6 : 0);
    if (g_mode != Mode::Off)
        hook_image(L"SingleMissionScreen.dll", "SingleMissionScreen.dll", kSmsStamp, kSmsSize, kSms, 2, g_sms,
                   g_sms_bad);
    if (g_mode == Mode::Save)
        hook_image(L"MissionEditor.dll", "MissionEditor.dll", kMeStamp, kMeSize, kMe, 1, g_me, g_me_bad);
    if (sm_n) hook_image(L"SingleMission.dll", "SingleMission.dll", kSmStamp, kSmSize, sm_defs, sm_n, g_sm, g_sm_bad);
    // The damage hooks: on a joined client (the remote block and the hit claims), and on a host that serves its
    // mission (gun hits on the clients' avatars go to their owners).
    if (!g_remote && !(g_mode == Mode::Save && host_configured())) return;
    // On a joined client: the host does the damage to buildings, and our own hits are claimed.
    static const HookDef kSmBuildings[] = {
        {0x22aa0, reinterpret_cast<void*>(&h_BuildingBlast), reinterpret_cast<void**>(&o_BuildingBlast),
         "world: SingleMission explosion on buildings", {0x55, 0x8b, 0xec, 0x56, 0x57, 0x8b, 0xf1, 0x8d, 0xbe}, 9},
        {0x22a60, reinterpret_cast<void*>(&h_BuildingRound), reinterpret_cast<void**>(&o_BuildingRound),
         "world: SingleMission gun round on a building", {0x55, 0x8b, 0xec, 0x56, 0x57, 0x8b, 0xf1, 0x8d, 0xbe}, 9},
    };
    if (g_remote)
        hook_image(L"SingleMission.dll", "SingleMission.dll", kSmStamp, kSmSize, kSmBuildings, 2, g_sm_buildings,
                   g_sm_buildings_bad, "this PC damages its own buildings, and the host does not see the hits");
    static const HookDef kWm[] = {
        {0x25a0, reinterpret_cast<void*>(&h_QueueBlast), reinterpret_cast<void**>(&o_QueueBlast),
         "world: WorldManager explosion queue (flak and copies' guns)", {0x55, 0x8b, 0xec, 0x51, 0x53, 0x56, 0x8b, 0xd9}, 8},
    };
    hook_image(L"WorldManager.dll", "WorldManager.dll", 0x51d21f8f, 0x1e000, kWm, 1, g_wm, g_wm_bad,
               "a joined PC's copied guns do flak damage there, and a host sends no flak bursts");
    // On a host: the bases wake for the joined pilots' jets too.
    static const HookDef kSmHost[] = {
        {0x36010, reinterpret_cast<void*>(&h_AreaUpdate), reinterpret_cast<void**>(&o_AreaUpdate),
         "world: SingleMission area update (bases wake for every jet)", {0x55, 0x8b, 0xec, 0x56, 0x8b, 0xf1, 0xf6, 0x46, 0x10}, 9},
    };
    if (g_mode == Mode::Save && host_configured()) {
        // Before the hook is there: the detour runs on worker threads and makes no loader call.
        if (HMODULE sm = GetModuleHandleW(L"SingleMission.dll")) base_wake_module(sm);
        hook_image(L"SingleMission.dll", "SingleMission.dll", kSmStamp, kSmSize, kSmHost, 1, g_sm_areas, g_sm_areas_bad,
                   "bases wake only for the host's jet");
        static const HookDef kSmLog[] = {
            {0x2e140, reinterpret_cast<void*>(&h_MissionLog), reinterpret_cast<void**>(&o_MissionLog),
             "world: SingleMission mission log (the joined pilots' debrief)", {0x55, 0x8b, 0xec, 0x83, 0xec, 0x08, 0x53, 0x56, 0x57}, 9},
        };
        hook_image(L"SingleMission.dll", "SingleMission.dll", kSmStamp, kSmSize, kSmLog, 1, g_sm_log, g_sm_log_bad,
                   "the joined pilots' debriefs miss their kills");
    }
#define LZ_DMG(K, ARGS, RVA, ...)                                                                         \
    {RVA, reinterpret_cast<void*>(&h_dmg##ARGS<K>), &g_dmg_orig[K], "world: damage block " #K, {__VA_ARGS__}, 9}
    static const HookDef kAo[] = {
        LZ_DMG(0, 5, 0x69210, 0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x83, 0xec, 0x40),
        LZ_DMG(1, 8, 0x693d0, 0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x83, 0xec, 0x4c),
        LZ_DMG(2, 6, 0x692f0, 0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x83, 0xec, 0x40),
        {0x42ac0, reinterpret_cast<void*>(&h_aircraft_kill_event), &g_o_aircraft_kill_event,
         "world: aircraft kill event (remote copies on a client)", {0x55, 0x8b, 0xec, 0x83, 0xec, 0x38, 0x56, 0x8b, 0xf1}, 9},
        {0x40d40, reinterpret_cast<void*>(&h_incoming_missile), &g_o_incoming_missile,
         "world: incoming-missile notice (avatars' auto-dispense)", {0x55, 0x8b, 0xec, 0x83, 0xec, 0x14, 0x56, 0x57, 0x8b}, 9},
        {0x48dd0, reinterpret_cast<void*>(&h_ground_contact), &g_o_ground_contact,
         "world: ground contact (remote copies on the ground)", {0x55, 0x8b, 0xec, 0x83, 0xec, 0x20, 0x56, 0x8b, 0xf1}, 9},
    };
    static const HookDef kGo[] = {
        LZ_DMG(3, 5, 0x18e60, 0x55, 0x8b, 0xec, 0x83, 0xec, 0x1c, 0x8b, 0x45, 0x08),
        LZ_DMG(4, 8, 0x14780, 0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x83, 0xec, 0x4c),
        LZ_DMG(5, 6, 0x146a0, 0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x83, 0xec, 0x40),
        {0x15aa0, reinterpret_cast<void*>(&h_ground_kill_event<0>), &g_o_ground_kill_event[0],
         "world: ground object kill event (remote copies on a client)", {0x55, 0x8b, 0xec, 0x83, 0xec, 0x38, 0x56, 0x8b, 0xf1}, 9},
    };
    static const HookDef kGm[] = {
        LZ_DMG(6, 5, 0x11500, 0x55, 0x8b, 0xec, 0x83, 0xec, 0x1c, 0x8b, 0x45, 0x08),
        LZ_DMG(7, 8, 0xbf70, 0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x83, 0xec, 0x4c),
        LZ_DMG(8, 6, 0xbe90, 0x55, 0x8b, 0xec, 0x8b, 0x45, 0x08, 0x83, 0xec, 0x40),
        {0xd290, reinterpret_cast<void*>(&h_ground_kill_event<1>), &g_o_ground_kill_event[1],
         "world: vehicle kill event (remote copies on a client)", {0x55, 0x8b, 0xec, 0x83, 0xec, 0x38, 0x56, 0x8b, 0xf1}, 9},
    };
    static const HookDef kNv[] = {
        LZ_DMG(9, 5, 0x35d0, 0x55, 0x8b, 0xec, 0x8b, 0x45, 0x14, 0xd9, 0x45, 0x10),
        LZ_DMG(10, 8, 0x3700, 0x55, 0x8b, 0xec, 0xd9, 0x45, 0x24, 0x8b, 0x45, 0x20),
        LZ_DMG(11, 6, 0x3660, 0x55, 0x8b, 0xec, 0x8b, 0x45, 0x1c, 0xd9, 0x45, 0x10),
        {0x12620, reinterpret_cast<void*>(&h_ground_kill_event<2>), &g_o_ground_kill_event[2],
         "world: ship kill event (remote copies on a client)", {0x55, 0x8b, 0xec, 0x83, 0xec, 0x38, 0x56, 0x8b, 0xf1}, 9},
    };
    static const HookDef kCm[] = {
        LZ_DMG(12, 5, 0x1760, 0x55, 0x8b, 0xec, 0x56, 0x6a, 0x14, 0x8b, 0xf1, 0xe8),
        LZ_DMG(13, 8, 0x1800, 0x55, 0x8b, 0xec, 0x51, 0x56, 0x8b, 0xf1, 0x83, 0x7e),
        LZ_DMG(14, 6, 0x17a0, 0x55, 0x8b, 0xec, 0x51, 0x56, 0x8b, 0xf1, 0x83, 0x7e),
        {0x1700, reinterpret_cast<void*>(&h_CruiseLevel), reinterpret_cast<void**>(&o_CruiseLevel),
         "world: cruise missile damage level", {0x55, 0x8b, 0xec, 0x83, 0x7d, 0x08, 0x00, 0x74, 0x07}, 9},
    };
#undef LZ_DMG
    hook_image(L"AircraftObject.dll", "AircraftObject.dll", kAoStamp, kAoSize, kAo, 6, g_ao, g_ao_bad);
    hook_image(L"GroundObject.dll", "GroundObject.dll", kGoStamp, kGoSize, kGo, 4, g_go, g_go_bad);
    hook_image(L"GroundMobileObject.dll", "GroundMobileObject.dll", kGmStamp, kGmSize, kGm, 4, g_gm, g_gm_bad);
    hook_image(L"NavalObject.dll", "NavalObject.dll", kNvStamp, kNvSize, kNv, 4, g_nv, g_nv_bad);
    hook_image(L"CruiseMissile.dll", "CruiseMissile.dll", 0x51d220fa, 0x1c000, kCm, 4, g_cm, g_cm_bad,
               "a copy of a cruise missile that is hit here ends here");
}

}  // namespace LazyWorks::SF2Patch::hooks
