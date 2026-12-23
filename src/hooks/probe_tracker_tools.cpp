// The probe's tracker-based developer tools (D snapshot, P puppet, M missile, R recorder, T/Y replay, J/K jump, U vantage
// point, B bench line-up, A/O/I lock probe, C handover test, and the automatic snapshot). All of this is deleted
// together with the aircraft and weapon trackers when they move to the netcode DLL (netcode-dll ticket 05, step 15):
// delete this file, probe_tracker_tools.h and their three call sites in probe_hooks.cpp. The hotkey thread is
// probe_hooks.cpp's; this file only answers its keys, and only once the tracker is active.
#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "hooks/hook_util.h"
#include "config.h"
#include "hooks/hooks.h"
#include "hooks/jet_layout.h"
#include "hooks/probe_keys_logic.h"
#include "hooks/probe_snap_logic.h"
#include "hooks/probe_tracker_tools.h"
#include "hooks/terrain_export.h"
#include "hooks/world_walk.h"
#include "log.h"
#include "text_codec.h"

namespace LazyWorks::SF2Patch::hooks {

/// <summary>The systems census of one aircraft (jet_census.cpp); ao is AircraftObject's base, or 0.</summary>
std::string jet_census(const void* object, uintptr_t ao);

namespace {

std::wstring dir_str() {
    const wchar_t* d = probe_output_dir();
    return d ? d : L"";
}

constexpr size_t kObjectSize = 0x9a8;  // the factory allocates this much per aircraft
constexpr size_t kPointerDump = 0x400;
constexpr size_t kMaxPointerDumps = 96;
constexpr size_t kNameChars = 63;

std::atomic<bool> g_dev_started{false};  // the tools are started (once, when the tracker is active)

bool write_file(const std::wstring& path, const void* data, size_t n, DWORD* error) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        *error = GetLastError();
        return false;
    }
    DWORD written = 0;
    bool ok = n == 0 || WriteFile(f, data, static_cast<DWORD>(n), &written, nullptr);
    ok = ok && written == n;
    *error = ok ? 0 : (GetLastError() ? GetLastError() : ERROR_WRITE_FAULT);  // before CloseHandle
    CloseHandle(f);
    return ok;
}

std::string to_utf8(const wchar_t* s) { return text::wide_to_utf8(s); }

std::wstring fmt(const wchar_t* format, ...) {
    wchar_t buf[64];
    va_list ap;
    va_start(ap, format);
    vswprintf_s(buf, format, ap);
    va_end(ap);
    return buf;
}

bool read_mem(const void* from, void* to, size_t n) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), from, to, n, &got) && got == n;
}

// How many bytes at p may be dumped as a "heap block": committed, private, read/write memory,
// clipped to the end of the region and to kPointerDump. 0 if p is not such memory.
size_t dumpable_bytes(const void* p) {
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(p, &mbi, sizeof(mbi)) != sizeof(mbi)) return 0;
    if (mbi.State != MEM_COMMIT || mbi.Type != MEM_PRIVATE || mbi.Protect != PAGE_READWRITE) return 0;
    const auto end = static_cast<const BYTE*>(mbi.BaseAddress) + mbi.RegionSize;
    const size_t room = static_cast<size_t>(end - static_cast<const BYTE*>(p));
    return room < kPointerDump ? room : kPointerDump;
}

std::atomic<unsigned> g_snapshot{0};  // last snapshot number; set once from the folder at start, then manual and auto count up

struct Block {
    size_t offset;
    std::vector<BYTE> bytes;
};
struct Copy {
    unsigned id = 0;
    wchar_t name[kNameChars + 1] = {};
    ULONGLONG created = 0;
    std::vector<BYTE> object;
    std::vector<Block> blocks;
    std::string census;  // manual snapshots only
};

// Under the table's shared lock we only copy memory (ReadProcessMemory, VirtualQuery) into heap buffers. The
// destructor hook needs the lock exclusively to remove an object, so no listed object can be freed while we read
// it. Files are written after the lock is released.
struct CopyCtx {
    std::vector<Copy> copies;
    size_t limit = SIZE_MAX;  // most aircraft to copy: the player first, then the others in table order
    size_t omitted = 0;
    bool failed = false;      // an allocation failed: copies was cleared
    bool census = false;      // add each aircraft's systems census
    uintptr_t ao = 0;         // AircraftObject.dll's base, for vtable RVAs (0: printed as 0)
};

void copy_one(const LiveAircraft& e, std::vector<Copy>& copies, const CopyCtx& ctx) {
    Copy c;
    c.object.resize(kObjectSize);
    if (!read_mem(e.obj, c.object.data(), kObjectSize)) return;
    const auto obj = reinterpret_cast<uintptr_t>(e.obj);
    c.id = static_cast<unsigned>(obj);
    wcsncpy_s(c.name, e.name, _TRUNCATE);
    c.created = e.created_ms;
    for (size_t off = 0; off + 4 <= kObjectSize && c.blocks.size() < kMaxPointerDumps; off += 4) {
        uint32_t value;
        memcpy(&value, c.object.data() + off, 4);
        if (value < 0x10000) continue;
        if (value >= obj && value < obj + kObjectSize) continue;  // the object itself or inside it
        const void* target = reinterpret_cast<const void*>(static_cast<uintptr_t>(value));
        const size_t bytes = dumpable_bytes(target);
        if (!bytes) continue;
        Block b{off, std::vector<BYTE>(bytes)};
        if (!read_mem(target, b.bytes.data(), bytes)) continue;
        c.blocks.push_back(std::move(b));
    }
    if (ctx.census) c.census = jet_census(e.obj, ctx.ao);
    copies.push_back(std::move(c));
}

// No exception may leave this function: the caller releases the table lock only after it returns normally.
void copy_cb(const LiveAircraft* list, size_t n, void* vctx) {
    auto& ctx = *static_cast<CopyCtx*>(vctx);
    try {
        size_t taken = 0;
        for (int pass = 0; pass < 2; ++pass) {
            for (size_t i = 0; i < n; ++i) {
                if (list[i].is_player != (pass == 0)) continue;
                if (taken >= ctx.limit) {
                    ++ctx.omitted;
                    continue;
                }
                ++taken;
                copy_one(list[i], ctx.copies, ctx);
            }
        }
    } catch (...) {
        ctx.copies.clear();
        ctx.copies.shrink_to_fit();
        ctx.failed = true;
    }
}

/// <summary>Writes snapshot number: the index, the aircraft dumps and, for an automatic one, world (the object table and terrain text).</summary>
unsigned write_snapshot(unsigned number, const wchar_t* tag, const std::vector<Copy>& copies, const std::string* world) {
    std::string index = std::to_string(number) + " " + std::to_string(GetTickCount64()) + "\n";
    unsigned aircraft = 0, dumps = 0, errors = 0;
    DWORD last_error = 0;
    auto put = [&](const std::wstring& path, const void* data, size_t n) {
        DWORD err = 0;
        if (write_file(path, data, n, &err)) return true;
        ++errors;
        last_error = err;
        return false;
    };
    for (const Copy& c : copies) {
        if (put(dir_str() + fmt(L"\\snap%03u%ls_%08x.bin", number, tag, c.id), c.object.data(), c.object.size())) ++aircraft;
        std::string offsets;
        for (const Block& b : c.blocks) {
            if (!put(dir_str() + fmt(L"\\snap%03u%ls_%08x_f%04zx.bin", number, tag, c.id, b.offset), b.bytes.data(),
                     b.bytes.size())) {
                continue;
            }
            char tag_text[16];
            sprintf_s(tag_text, "%s%zx", offsets.empty() ? "" : ",", b.offset);
            offsets += tag_text;
            ++dumps;
        }
        // ptr created_tick vtable offsets name  (the name is last: it may contain spaces)
        uint32_t vtable;
        memcpy(&vtable, c.object.data(), 4);
        char line[64];  // fixed-size fields only; the offsets list is appended to the string directly
        sprintf_s(line, "%08x %llu %08x ", c.id, c.created, vtable);
        index += line;
        index += offsets.empty() ? "-" : offsets;
        index += ' ';
        index += to_utf8(c.name);
        index += "\n";
    }
    if (world) put(dir_str() + fmt(L"\\snap%03u%ls_world.txt", number, tag), world->data(), world->size());
    std::string census;
    for (const Copy& c : copies) {
        if (c.census.empty()) continue;
        census += to_utf8(c.name) + "\n" + c.census + "\n";
    }
    if (!census.empty()) put(dir_str() + fmt(L"\\snap%03u%ls_census.txt", number, tag), census.data(), census.size());

    put(dir_str() + fmt(L"\\snap%03u%ls.txt", number, tag), index.data(), index.size());
    const char* kind = *tag ? "auto " : "";
    if (errors) {
        LOG("probe: %ssnapshot %u: %u aircraft, %u pointer dumps -> %ls, %u write errors (last error %lu)", kind, number,
            aircraft, dumps, dir_str().c_str(), errors, last_error);
    } else {
        LOG("probe: %ssnapshot %u: %u aircraft, %u pointer dumps -> %ls", kind, number, aircraft, dumps, dir_str().c_str());
    }
    return errors;
}

void take_snapshot() {
    const unsigned number = ++g_snapshot;
    CopyCtx ctx;
    ctx.census = true;
    HMODULE ao = GetModuleHandleW(L"AircraftObject.dll");
    if (ao && is_expected_build(ao, jet::kAoStamp, jet::kAoSize, "AircraftObject.dll"))
        ctx.ao = reinterpret_cast<uintptr_t>(ao);
    probe_with_aircraft(copy_cb, &ctx);
    if (ctx.failed) {
        LOG("probe: snapshot %u: out of memory; dropped", number);
        return;
    }
    write_snapshot(number, L"", ctx.copies, nullptr);
}

// Automatic snapshot, ten seconds into each flight.
constexpr double kAutoDelaySeconds = 10.0;
constexpr size_t kAutoKeepFlights = 5;
constexpr size_t kAutoMaxAircraft = 32;     // the player and the first others: bounds the work done in one frame
constexpr unsigned kMaxSnapshotNumber = 99999;  // a larger number in the folder is not ours: ignored when seeding

// Highest snapshot number already in the folder, so a new session never overwrites an old snapshot.
unsigned scan_highest_snapshot() {
    unsigned highest = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir_str() + L"\\snap*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        bool is_auto;
        const long n = probe_snapshot_number(fd.cFileName, &is_auto);
        if (n > 0 && static_cast<unsigned>(n) <= kMaxSnapshotNumber && static_cast<unsigned>(n) > highest) highest = static_cast<unsigned>(n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return highest;
}

// Deletes the files of all but the newest kAutoKeepFlights automatic snapshots. Only names matching snapNNN_auto.
void prune_auto_snapshots() {
    std::vector<long> numbers;
    std::vector<std::pair<long, std::wstring>> files;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir_str() + L"\\snap*_auto*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        bool is_auto;
        const long n = probe_snapshot_number(fd.cFileName, &is_auto);
        if (!is_auto || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        numbers.push_back(n);
        files.emplace_back(n, dir_str() + L"\\" + fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    const std::vector<long> old = probe_auto_numbers_to_delete(numbers, kAutoKeepFlights);
    for (const auto& f : files)
        if (std::find(old.begin(), old.end(), f.first) != old.end()) DeleteFileW(f.second.c_str());
}

std::atomic<HANDLE> g_auto_writer{nullptr};  // the latest writer thread; closed once it has ended

// True if no writer is running. Never waits: the game thread must not stall on a slow disk.
bool writer_idle() {
    HANDLE h = g_auto_writer.load();
    if (!h) return true;
    if (WaitForSingleObject(h, 0) != WAIT_OBJECT_0) return false;
    CloseHandle(g_auto_writer.exchange(nullptr));
    return true;
}

// DLL detach: waits at most 1 s for a running writer (none if it has already ended), then leaves it.
void retire_writer(HANDLE h) {
    if (!h) return;
    WaitForSingleObject(h, 1000);
    CloseHandle(h);
}

struct AutoJob {
    unsigned number = 0;
    std::vector<Copy> copies;
    std::string world;
};

DWORD WINAPI auto_snapshot_thread(LPVOID p) {
    std::unique_ptr<AutoJob> job(static_cast<AutoJob*>(p));
    if (write_snapshot(job->number, L"_auto", job->copies, &job->world) == 0) prune_auto_snapshots();
    return 0;
}

// Game thread: the memory is read here (the object table and terrain readers are game-thread only); the files are
// written by a short-lived thread. Developer-only: the copy of up to kAutoMaxAircraft aircraft (about 100 KB and 200
// system calls each) and the world text (capped lines) run in one frame, so the frame may hitch. An exception drops
// the snapshot. See lazy-sf2-recon: recon-notes §20.
void take_auto_snapshot(double game_time) {
    static std::atomic<bool> logged_busy{false}, logged_fail{false};
    if (!writer_idle()) {  // a slow disk: skip this flight rather than stall or pile up writers
        if (!logged_busy.exchange(true)) LOG("probe: the previous auto snapshot is still being written; skipping this one");
        return;
    }
    try {
        std::unique_ptr<AutoJob> job(new AutoJob);
        job->number = ++g_snapshot;
        CopyCtx ctx;
        ctx.limit = kAutoMaxAircraft;
        probe_with_aircraft(copy_cb, &ctx);
        if (ctx.failed) throw std::bad_alloc();
        job->copies = std::move(ctx.copies);
        char line[160];
        sprintf_s(line, "auto snapshot %u at game time %.1f s\n", job->number, game_time);
        job->world = line;
        if (ctx.omitted) {
            sprintf_s(line, "aircraft: %zu copied, %zu omitted (cap %zu, the player first)\n", job->copies.size(),
                      ctx.omitted, kAutoMaxAircraft);
            job->world += line;
        }
        world_walk_summary(job->world);
        TerrainInfo terrain;
        if (terrain_basics(terrain)) {
            sprintf_s(line, "terrain: id=%s size=%dx%d spacing=%.1f geo=%s", terrain.id.c_str(), terrain.w, terrain.h,
                      terrain.spacing, terrain.has_geo ? "yes" : "no");
            job->world += line;
            if (terrain.has_geo) {
                sprintf_s(line, " lon=%.5f lat=%.5f", terrain.geo_lon, terrain.geo_lat);
                job->world += line;
            }
            job->world += " name=" + terrain.full_name + "\n";
        } else {
            job->world += "terrain: not available\n";
        }
        job->world += "mission (MSN): not read (no safe accessor yet)\n";
        const unsigned number = job->number;
        if (HANDLE t = CreateThread(nullptr, 0, auto_snapshot_thread, job.get(), 0, nullptr)) {
            job.release();
            g_auto_writer.store(t);
        } else {
            LOG("probe: auto snapshot %u: could not start the writer thread (error %lu)", number, GetLastError());
        }
    } catch (...) {
        if (!logged_fail.exchange(true)) LOG("probe: an auto snapshot ran out of memory and was dropped");
    }
}

uint32_t g_auto_epoch = 0xffffffffu;  // game thread only
bool g_auto_pending = false;
double g_auto_start_game = 0;
ULONGLONG g_auto_start_wall = 0;

// Step callback: a new player epoch is a new flight; the snapshot is due kAutoDelaySeconds later (wall time if the
// game clock is not usable).
void auto_step(void*, float, bool is_player) {
    if (!is_player || !sim_player_known()) return;
    const uint32_t epoch = sim_player_epoch();
    const double t = sim_game_time();
    if (epoch != g_auto_epoch) {
        g_auto_epoch = epoch;
        g_auto_pending = true;
        g_auto_start_game = t;
        g_auto_start_wall = GetTickCount64();
    }
    if (!g_auto_pending) return;
    const bool clock_ok = std::isfinite(t) && t >= g_auto_start_game;
    const double elapsed = clock_ok ? t - g_auto_start_game
                                    : static_cast<double>(GetTickCount64() - g_auto_start_wall) / 1000.0;
    if (elapsed < kAutoDelaySeconds) return;
    g_auto_pending = false;
    take_auto_snapshot(t);
}

void dispatch(ProbeKey k) {
    switch (k) {
        case ProbeKey::Snapshot: take_snapshot(); break;
        case ProbeKey::Puppet: puppet_toggle(); break;
        case ProbeKey::Missile: missile_spawn_request(); break;
        case ProbeKey::Recorder: recorder_toggle(); break;
        case ProbeKey::Replay: replay_toggle(); break;
        case ProbeKey::ReplayRate: replay_cycle_rate(); break;
        case ProbeKey::Jump: player_jump_request(true); break;
        case ProbeKey::Nudge: player_jump_request(false); break;
        case ProbeKey::Handover: handover_probe_request(); break;
        case ProbeKey::LockPlace: lock_probe_request(1); break;
        case ProbeKey::LockOn: lock_probe_request(2); break;
        case ProbeKey::LockAi: lock_probe_request(3); break;
        case ProbeKey::Vantage: player_vantage_request(); break;
        case ProbeKey::Bench: bench_lineup_request(); break;
        default: break;
    }
}

}  // namespace

void probe_tracker_tools_shutdown() { retire_writer(g_auto_writer.exchange(nullptr)); }

void probe_tracker_tools_poll(uint32_t fired) {
    if (!g_dev_started.load()) return;  // the tracker is not active yet: the tools do nothing
    for (int i = 0; i < static_cast<int>(ProbeKey::Count); ++i) {
        const auto k = static_cast<ProbeKey>(i);
        if (probe_key_needs_tracker(k) && probe_key_fired(fired, k)) dispatch(k);
    }
}

void probe_tracker_tools_on_modules_loaded() {
    if (!probe_output_dir()) return;
    missile_spawn_on_modules_loaded();  // own build check and once-flag
    if (g_dev_started.load() || !aircraft_track_active()) return;  // the tracker hooks the aircraft first
    if (g_dev_started.exchange(true)) return;
    recorder_on_modules_loaded();  // registers its step callback (once)
    replay_on_modules_loaded();    // likewise
    player_jump_on_modules_loaded();
    lock_probe_on_modules_loaded();
    bench_lineup_on_modules_loaded();
    step_order_on_modules_loaded();
    handover_on_modules_loaded();  // the handover probe (Ctrl+Shift+C) and the client's paced offer
    g_snapshot = scan_highest_snapshot();
    if (sim_register_step_callback(auto_step)) {
        LOG("probe: an automatic snapshot is taken %.0f s into each flight (the newest %zu flights are kept)",
            kAutoDelaySeconds, kAutoKeepFlights);
    } else {
        LOG("probe: no free step callback slot; no automatic snapshots");
    }
}

}  // namespace LazyWorks::SF2Patch::hooks
