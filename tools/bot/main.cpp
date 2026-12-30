// lazysf2-bot: a headless synthetic client for the host mode, or (--serve) a synthetic host for the client mode.
// Developer tool, not shipped.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <thread>
#include <vector>

#include "bot_client.h"
#include "bot_serve.h"
#include "net/mission_fetch.h"
#include "hooks/world_files.h"
#include "net/world_proto.h"

namespace {

void usage() {
    std::printf(
        "lazysf2-bot --host ADDR:PORT [--callsign BOT1] [--aircraft F-4E]\n"
        "            [--script straight|orbit|breaks|climb|formation] [--offset R,B,U] [--rate HZ] [--duration SECONDS]\n"
        "            [--loss PERCENT] [--jitter MS] [--config HEX] [--gear up|down] [--lag MS] [--log-remote] [--drop] [--world-join] [--log FILE]\n"
        "            [--at X,Y] [--claim P,AREA,INDEX,WEAPON,ENERGY_J,EVERY_S (with --world-join)]\n"
        "            [--building X,Y,Z,WEAPON,ENERGY_J,RADIUS_M,EVERY_S (with --world-join)]\n"
        "lazysf2-bot --serve PORT [--bind ADDR] [--callsign BOTHOST] [--aircraft F-4E] [--script straight|orbit|breaks|climb]\n"
        "            [--start X,Y,Z,HEADING] [--lag MS] [--pause-at S --pause-for S] [--record DIR] [--duration SECONDS]\n"
        "            [--mission world_NNN.msn [--seats MEMBERS,HOST_MEMBER]] [--world world_NNN.manifest.txt]\n"
        "            [--world-event destroyed|awake|asleep,A|G,SLOT,MEMBER,SECONDS ...] [--jet none|ab|guns|ab+guns]\n"
        "            [--hit A|G,SLOT,MEMBER,EVERY_S | --hit P,AREA,INDEX,EVERY_S] [--placed AREA,INDEX,VALUE,AT_S ...]\n"
        "            [--kill-log A|G|P,A,B,AT_S ...]\n"
        "            [--launch WEAPON,GUIDED,A|G|N,SLOT,MEMBER,EVERY_S | WEAPON,GUIDED,P,AREA,INDEX,EVERY_S [--launch-station N]\n"
        "            [--launch-effectiveness 0|1|2] [--launch-shooter G|P|A,A,B,X,Y,Z] [--launch-end AFTER_S,KIND,X,Y,Z]\n"
        "            [--launch-path FOR_S,SPEED,RADIUS_M,PERIOD_S] [--launch-hit SPEED,MISS_M]]\n"
        "            [--radar-mode K,A,B,MODE ...] [--jet-lock HOLD|SECONDS] [--radar-lock HOLD|SECONDS]\n"
        "            [--gun-fire K,A,B,GUN ...] [--flak GUN,OFF_M,PER_S]\n"
        "            [--stores [WEAPON]] [--damage [A,SLOT,MEMBER]] [--clock S] [--seat-state] [--log FILE]\n"
        "lazysf2-bot --serve-lobby PORT --content HEX --mission world_NNN.msn [--world world_NNN.manifest.txt]\n"
        "            [--difficulty S,FM,WE,AV,TG,HUD,LD,COL,BO,AMMO,FUEL] [--pilots-use 0|1] [--bind ADDR] [--callsign BOTHOST]\n"
        "            [--placed AREA,INDEX,VALUE,AT_S ...] [--duration SECONDS] [--log FILE]\n"
        "            [--kill-log A|G|P,A,B,AT_S ...]\n"
        "            [--launch WEAPON,GUIDED,KIND,A,B,EVERY_S [--launch-shooter G|P|A,A,B,X,Y,Z]\n"
        "            [--launch-end AFTER_S,KIND,X,Y,Z] [--launch-path FOR_S,SPEED,RADIUS_M,PERIOD_S]\n"
        "            [--launch-hit SPEED,MISS_M]]\n"
        "            [--radar-mode K,A,B,MODE ...] [--jet-lock HOLD|SECONDS] [--radar-lock HOLD|SECONDS]\n"
        "            [--gun-fire K,A,B,GUN ...] [--flak GUN,OFF_M,PER_S]\n"
        "lazysf2-bot --fetch ADDR:PORT --out DIR [--duration SECONDS]\n"
        "lazysf2-bot --lobby ADDR:PORT --content HEX [--callsign BOT1] [--seat N] [--duration SECONDS] [--log FILE]\n"
        "            [--launch WEAPON,GUIDED,A|G|N,SLOT,MEMBER,EVERY_S | WEAPON,GUIDED,P,AREA,INDEX,EVERY_S\n"
        "            [--launch-station N|auto] [--launch-from FILE] [--launch-effectiveness 0|1|2]]\n"
        "            [--at X,Y] [--claim P,AREA,INDEX,WEAPON,ENERGY_J,EVERY_S]\n"
        "            [--building X,Y,Z,WEAPON,ENERGY_J,RADIUS_M,EVERY_S]\n"
        "Every mode needs the session password: --password TEXT, or LAZYSF2_PASSWORD (the host proves it by challenge;\n"
        "the password never travels).\n"
        "Client defaults: 127.0.0.1:7777, BOT1, F-4E, straight, 30 Hz, 30 s, no loss, no jitter, no lag.\n"
        "--script formation flies on the host's predicted jet, --offset metres right, back and up in its heading frame\n"
        "(default 150,50,0); before the first host State it flies straight on from the Welcome's join position.\n"
        "--jitter delays each State by a random 0..MS before it is sent, so States can overtake each other: on the\n"
        "sequenced (unreliable) channel a late State is dropped by the host, so jitter also acts as extra loss.\n"
        "--config HEX sends this JetFrame configuration word (0x8900 = gear down, flaps, wheel brakes, as a parked jet)\n"
        "--gear up|down sets or clears the gear-down bit (0x800) of that word\n"
        "--lag holds every packet sent and every packet received for MS (a fixed delay each way).\n"
        "--log-remote logs one line per second per remote jet. --drop exits without Bye (tests the host's 5 s timeout).\n"
        "--world-join joins a shared-world host: asks for its mission (a seat tag), then Hello with that tag, and counts\n"
        "the world stream and events it gets.\n"
        "--lobby joins a host's lobby as a pilot, as the game's join screen does: it shows in the roster with its\n"
        "callsign, asks for seat N (1-based, as the lobby shows it) once the host has a mission, presses Ready for that\n"
        "mission (again after each new one), logs each roster change, and when the host launches follows it as a\n"
        "--world-join client with the lobby's tag for --duration (default 30 s) flying --script (orbit unless given), then leaves. --content is the host's\n"
        "build check (its lazysf2.log: \"lobby: build check 0x...\"); another value is kept out. Exit code 0 ok\n"
        "(the flight's code if it flew), 2 refused or stopped, 3 no roster within 15 s.\n"
        "--serve-lobby hosts a lobby for --mission, as the game's host does: pilots join, pick seats and press Ready; 3 s\n"
        "after at least one pilot is there and every pilot is Ready it launches, then serves the flight as --serve\n"
        "(--duration counts from the launch; default until Ctrl+C). The host difficulty roster carries is --difficulty\n"
        "(Simulation 0 Easy..3 Custom, then the ten keys 0..2; default all Hard = 2) and --pilots-use (default 1). The bot\n"
        "host takes the last seat of the last friendly flight. Exit code 2 if no launch within 10 minutes.\n"
        "Client exit code 0 ok, 1 bad arguments, 2 cannot connect (bad address, refused), 3 no ENet connection within\n"
        "4 s, or no Welcome within 60 s of the Hello, 4 the host closed the connection or went silent for 4 s.\n"
        "Serve defaults: bind 127.0.0.1, BOTHOST, F-4E, orbit, until Ctrl+C. The jet's States go out at 20 Hz. Without\n"
        "--start (HEADING in degrees) the jet starts 2 km ahead of the client's first State, at its altitude and heading,\n"
        "and a second Welcome puts the client on its wing. --pause-at S --pause-for S freezes the host time S seconds\n"
        "after the jet starts. --record writes DIR\\botserve_NNN.lzst. --lag here delays the handling of what arrives\n"
        "and the jet's States, not the Pongs. --jet ab sends the jet's controls (AvatarState) on a 14 s\n"
        "cycle: idle 4 s, Mil 4 s, full afterburner 4 s, engines off 2 s; guns fires the primary gun 1 s in every 4 s.\n"
        "--hit A,SLOT,MEMBER,EVERY_S sends a scripted 20 kJ gun hit on that jet (the client's seat) every EVERY_S s.\n"
        "--launch WEAPON,GUIDED,A|G|N,SLOT,MEMBER,EVERY_S releases WEAPON (a weapon type name, GUIDED 0 or 1) from the\n"
        "jet's station 0 at that target (N: none) every EVERY_S s; the jet's own key is its seat in the --hit slot,\n"
        "or with --lobby the seat the host gave it (--world-join: the one in the host's SeatState).\n"
        "--launch-station N releases from station N (0..31) instead. --launch-station auto (--lobby, --world-join) takes\n"
        "the lowest station of the host's loadout that holds WEAPON and has stores left, one store a release, so the\n"
        "host's avatar drops its own store; with none, nothing is released.\n"
        "--launch-effectiveness 0|1|2 is the Weapon Effectiveness the bot's launches carry (default 2); a host with\n"
        "\"Pilots use my difficulty\" on replaces it with its own.\n"
        "--launch-shooter G|P|A,A,B,X,Y,Z (--serve, --serve-lobby; needs --launch) makes the launch that object's instead of\n"
        "the jet's: without a station, from X,Y,Z (m) towards the client's jet at 50 m/s. Such is a launch by the AI.\n"
        "--launch-end AFTER_S,KIND,X,Y,Z (--serve, --serve-lobby; needs a guided --launch) sends a MissileEnd AFTER_S\n"
        "(under the launch period) after each launch: KIND 0 nothing to show, 1 land, 2 water, 3 hit or air burst, 4\n"
        "self-destruct; X,Y,Z (m: east, north, up) from the launch's place.\n"
        "--launch-path FOR_S,SPEED,RADIUS_M,PERIOD_S (--serve, --serve-lobby; needs a guided --launch) sends each launch's\n"
        "missile path for FOR_S (under the launch period), 10 times a second: a corkscrew from the launch's place along its\n"
        "heading at SPEED m/s, round a circle of RADIUS_M once in PERIOD_S. Then the client's copy flies by itself.\n"
        "--launch-hit SPEED,MISS_M (--serve, --serve-lobby; needs a guided --launch; not with --launch-end, --launch-path\n"
        "or --jet-lock) aims each launch at the bot's own jet (no launch without a seat for it: --mission or a lobby). Its\n"
        "missile homes on the jet at SPEED m/s from the launch's place (--launch-shooter), turning at most 30 g, with its\n"
        "path sent 10 times a second. MISS_M 0: it hits, one MissileEnd of kind 3 near the jet. MISS_M up to 300: it\n"
        "passes that far off, flies on for 3 s and ends with kind 4. Not there at the next launch: kind 0.\n"
        "With --lag, the missile states and ends of --launch-hit, --launch-path and --launch-end are held for MS too.\n"
        "--radar-mode K,A,B,MODE (--serve, --serve-lobby; up to 4 times) sets the radar of object K,A,B (K: A, G or P)\n"
        "to MODE (1 search, 2 track, 3 lock, 4 launch) every 10 s, at the client's jet (mode 1: no target), and 5 s\n"
        "later to off.\n"
        "--gun-fire K,A,B,GUN (--serve, --serve-lobby; up to 4 times) fires that gun of object K,A,B (GUN 0 to 255: its\n"
        "place in the object's systems) for 5 s every 10 s, at the client's jet.\n"
        "--flak GUN,OFF_M,PER_S (--serve, --serve-lobby; once) places PER_S (1 to 40) flak bursts a second of gun type\n"
        "GUN (0 to 32767) for 5 s every 10 s, each due 1 s later where the client's jet will be then, OFF_M (0 to 2000)\n"
        "metres to the side, alternately left and right of its path.\n"
        "--jet-lock HOLD|SECONDS (--serve, --serve-lobby) locks the radar of the bot's jet on the client's seat from the\n"
        "Welcome on. SECONDS (under the --launch period less 3 s) drops the lock that long after each --launch and has it\n"
        "back 3 s before the next one. The\n"
        "jet's --launch then leaves 20 degrees right of the client, so a missile that does not guide visibly misses.\n"
        "--radar-lock HOLD|SECONDS (--serve, --serve-lobby; needs --launch-shooter) puts the shooter's radar at mode 4 on\n"
        "the launch's target right before each launch, and with SECONDS (under the --launch period) off that long after\n"
        "it. The launch then leaves 20 degrees right of the client, so a missile that does not guide visibly misses.\n"
        "--launch-from FILE (with --lobby) releases from the point in FILE\n"
        "(X Y Z HEADING, degrees), read at each release, instead of from the jet; nothing is released while it is missing.\n"
        "--stores sends the jet's loadout (station 1: WEAPON x2, default AIM-9J) every 10 s and its consumables (fuel,\n"
        "rounds, chaff, flares) every 2 s. --damage plays a damage story on the jet (hit 3 s, part lost 6 s, fire 8 s,\n"
        "ejection 10 s, destroyed 12 s; the attacker A,SLOT,MEMBER if given) and 2 flares every 5 s. --clock S sends\n"
        "the world owner's mission clock (S seconds at the Welcome, then running) every 2 s. --seat-state sends the\n"
        "client its seat's state as a late joiner gets it (airborne 3 km ahead, 2,000 kg fuel, an AIM-9J).\n"
        "Base objects (placed records of the world manifest, key kind P): AREA and INDEX are the two numbers of its\n"
        "\"P AAAA.IIII\" line. --launch and --hit take P,AREA,INDEX in place of KIND,SLOT,MEMBER.\n"
        "--at X,Y (client) flies the orbit round that point of the mission's world (metres, as the manifest's pos; far\n"
        "places are fine, up to 8,000 km), at 3,000 m and 220 m/s, about 1.75 km from it. It implies --script orbit.\n"
        "--claim P,AREA,INDEX,WEAPON,ENERGY_J,EVERY_S (--lobby or --world-join) launches WEAPON unguided at that object\n"
        "every EVERY_S s and 2 s later claims the hit: a blast of ENERGY_J joules and 30 m radius at the object. The host\n"
        "takes it from within 40 km of the object (use --at). ENERGY_J is whole joules, 100 to 429496729500, sent in\n"
        "units of 100 J.\n"
        "--building X,Y,Z,WEAPON,ENERGY_J,RADIUS_M,EVERY_S (--lobby or --world-join) launches WEAPON unguided every\n"
        "EVERY_S s and 2 s later claims its blast on the buildings at X,Y,Z (metres in the mission's world), of ENERGY_J\n"
        "joules (0 to 429496729500) and RADIUS_M metres (0 to 655). The host refuses the claim if the bot's jet is over\n"
        "40 km from that place (use --at), over 500 m radius or over 200000000000 J.\n"
        "--kill-log A|G|P,A,B,AT_S (--serve, --serve-lobby; may be repeated) sends one log entry AT_S seconds after the\n"
        "client's Welcome: the client's seat killed that aircraft or ground object, or destroyed that building (P).\n"
        "--placed AREA,INDEX,VALUE,AT_S (--serve, --serve-lobby; may be repeated) sends that building's damage VALUE\n"
        "(0..100) once, AT_S seconds after the client's Welcome. A --hit on P is addressed to the object, but the game's\n"
        "client applies only hits on its own jet, so it drops it.\n"
        "Serve exit code 0 ok, 1 bad arguments, 2 cannot listen.\n");
}

bool to_double(const char* s, double* out) {
    char* end = nullptr;
    *out = std::strtod(s, &end);
    return end && end != s && !*end && std::isfinite(*out);
}

/// <summary>"a,b,c" (n numbers, comma separated) into out.</summary>
bool to_doubles(const char* s, double* out, int n) {
    std::string rest = s;
    for (int i = 0; i < n; ++i) {
        const size_t comma = rest.find(',');
        if ((i + 1 < n) != (comma != std::string::npos)) return false;
        const std::string part = i + 1 < n ? rest.substr(0, comma) : rest;
        if (!to_double(part.c_str(), &out[i])) return false;
        if (i + 1 < n) rest = rest.substr(comma + 1);
    }
    return true;
}

FILE* g_logfile = nullptr;
std::atomic<bool> g_cancel{false};
std::atomic<bool> g_done{false};  // the run has returned (its Bye is out)

void log_line(const char* line) {
    std::printf("%s\n", line);
    std::fflush(stdout);
    if (g_logfile) {
        std::fprintf(g_logfile, "%s\n", line);
        std::fflush(g_logfile);
    }
}

BOOL WINAPI on_ctrl(DWORD type) {
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT && type != CTRL_CLOSE_EVENT) return FALSE;
    g_cancel.store(true);  // the run ends with a Bye
    // Closing the console window ends the process as soon as this returns: wait (on this handler thread) for the run
    // to send its Bye, within the system's 5 s limit.
    if (type == CTRL_CLOSE_EVENT)
        for (int i = 0; i < 450 && !g_done.load(); ++i) Sleep(10);
    return TRUE;
}

}  // namespace

bool read_file(const std::string& path, std::vector<uint8_t>* out) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    bool ok = n > 0 && n <= static_cast<long>(LazyWorks::SF2Patch::net::kMissionMaxRaw);
    if (ok) {
        out->resize(static_cast<size_t>(n));
        ok = std::fread(out->data(), 1, out->size(), f) == out->size();
    }
    std::fclose(f);
    return ok;
}

bool write_file(const std::string& path, const void* data, size_t n) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return false;
    const bool ok = std::fwrite(data, 1, n, f) == n;
    std::fclose(f);
    return ok;
}

// world_NNN.msn -> world_NNN.sidecar.txt (the mod's companion rule).
std::string sidecar_path(const std::string& msn) {
    std::string base = msn;
    if (base.size() >= 4 && _stricmp(base.c_str() + base.size() - 4, ".msn") == 0) base.resize(base.size() - 4);
    return base + ".sidecar.txt";
}

void fetch_log(const char* line) { log_line(line); }

// The aircraft of a world manifest, for --world: every live aircraft member except member 0 of the player's slot (the
// host's own jet, which travels as Phase 4 States). The key table's members take every aircraft member.
bool load_world(const char* path, std::vector<LazyWorks::SF2Patch::bot::ServeConfig::WorldObj>* out,
                std::vector<LazyWorks::SF2Patch::bot::KeyMember>* keys) {
    namespace hk = LazyWorks::SF2Patch::hooks;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return false;
    char line[512];
    int player_slot = -1;
    std::vector<hk::ManifestEntry> es;
    while (std::fgets(line, sizeof(line), f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        unsigned ps = 0;
        if (sscanf_s(s.c_str(), "H player=A %u.", &ps) == 1) player_slot = static_cast<int>(ps);
        hk::ManifestEntry e;
        if (!hk::parse_manifest_line(s, &e) || e.kind != 'A' || e.b < 0) continue;
        keys->push_back({static_cast<uint16_t>(e.a), static_cast<uint8_t>((std::min)(e.b, 254)),
                         e.state == hk::ManifestEntry::Object ? e.type : "?"});
        if (e.state == hk::ManifestEntry::Object && e.has_pose) es.push_back(e);
    }
    std::fclose(f);
    for (const auto& e : es) {
        if (e.a == player_slot && e.b == 0) continue;
        LazyWorks::SF2Patch::bot::ServeConfig::WorldObj o;
        o.kind = 1;
        o.a = static_cast<uint16_t>(e.a);
        o.b = static_cast<uint16_t>(e.b);
        o.pos[0] = e.pos[0], o.pos[1] = e.pos[1], o.pos[2] = e.pos[2];
        o.heading = e.heading;
        out->push_back(o);
    }
    char b[160];
    std::snprintf(b, sizeof(b), "bot: world from %s: %zu aircraft (player slot %d)", path, out->size(), player_slot);
    log_line(b);
    return !out->empty();
}

// --lobby: a pilot in a host's lobby (roster, seat, Ready), following the host's Launch as a world-join client.
int run_lobby(const std::string& spec, uint32_t content, int seat, LazyWorks::SF2Patch::bot::BotConfig cfg) {
    namespace net = LazyWorks::SF2Patch::net;
    namespace bot = LazyWorks::SF2Patch::bot;
    const size_t colon = spec.rfind(':');
    const int port = colon == std::string::npos ? 0 : std::atoi(spec.c_str() + colon + 1);
    if (colon == std::string::npos || port <= 0 || port > 65535) return 1;
    net::MissionFetch fetch;
    const net::AuthClient auth(cfg.password);
    const uint32_t tag = (GetTickCount() ^ (GetCurrentProcessId() << 12)) | 1u;
    fetch.enable_lobby(cfg.callsign.c_str(), content);
    if (!fetch.start(spec.substr(0, colon).c_str(), static_cast<uint16_t>(port), tag, auth, fetch_log, 1000)) return 2;
    char b[300];
    std::snprintf(b, sizeof(b), "bot lobby: joining %s as \"%s\" (tag 0x%08x, content 0x%08x)", spec.c_str(),
                  cfg.callsign.c_str(), static_cast<unsigned>(tag), static_cast<unsigned>(content));
    log_line(b);
    uint32_t ready_for = 0, flown = 0, shown_id = 0xffffffffu;
    int shown_seat = -2, shown_count = -1;
    uint32_t shown_launch = 0xffffffffu;
    std::string shown_diff;
    bool asked = false, kept_out = false;
    int code = 0;
    const ULONGLONG give_up = GetTickCount64() + 600000;  // ten minutes in the lobby at most
    const ULONGLONG no_host = GetTickCount64() + 15000;   // ... and 15 s without a roster
    bool have_roster = false;
    while (!g_cancel.load() && GetTickCount64() < give_up) {
        if (!have_roster && GetTickCount64() > no_host) {
            log_line("bot lobby: no roster from the host in 15 s");
            code = 3;
            break;
        }
        if (fetch.state() != net::MissionFetch::State::Running || fetch.wrong_password() || fetch.host_unknown()) {
            log_line(fetch.wrong_password() ? "bot lobby: the host refused the session password"
                                            : "bot lobby: the fetch stopped (no host?)");
            code = 2;
            break;
        }
        net::LobbyRosterMsg r{};
        uint32_t rtt = 0;
        if (fetch.roster(&r, &rtt)) {
            have_roster = true;
            if (r.result == net::kLobbyContent) {
                if (!kept_out) log_line("bot lobby: the host's content hash differs; kept out (check --content)");
                kept_out = true;
            }
            const int you = r.your_seat == net::kNoSeat ? -1 : r.your_seat;
            static const char* const kSim[] = {"Easy", "Normal", "Hard", "Custom"};
            char diff[96];
            if (r.difficulty_flags & 1)
                std::snprintf(diff, sizeof(diff), "host's %s (pilots use)", kSim[r.difficulty[0] & 3]);
            else
                std::snprintf(diff, sizeof(diff), "each pilot's own");
            if (r.mission_id != shown_id || you != shown_seat || r.count != shown_count || r.launch_seq != shown_launch ||
                shown_diff != diff) {
                shown_diff = diff;
                shown_id = r.mission_id;
                shown_seat = you;
                shown_count = r.count;
                shown_launch = r.launch_seq;
                std::string rows;
                for (size_t i = 0; i < r.count; ++i) {
                    const net::LobbyRow& row = r.rows[i];
                    char one[64];
                    std::snprintf(one, sizeof(one), "%s#%d %s%s", i ? ", " : "", row.seat == net::kNoSeat ? 0 : row.seat + 1,
                                  row.callsign[0] ? row.callsign : "AI",
                                  (row.flags & net::kLobbyRowHost) ? " (host)" : (row.flags & net::kLobbyRowReady) ? " (ready)" : "");
                    rows += one;
                }
                std::snprintf(b, sizeof(b), "bot lobby: mission 0x%08x, %u seats, our seat #%d, launch %u%s, ping %u ms, difficulty: %s: %s",
                              static_cast<unsigned>(r.mission_id), static_cast<unsigned>(r.members), you + 1,
                              static_cast<unsigned>(r.launch_seq & ~net::kLaunchFlying),
                              (r.launch_seq & net::kLaunchFlying) ? " (flying)" : "", static_cast<unsigned>(rtt), diff, rows.c_str());
                log_line(b);
            }
            if (seat > 0 && !asked && r.members > 0 && r.result != net::kLobbyContent) {
                asked = true;
                fetch.want_seat(seat - 1);
                std::snprintf(b, sizeof(b), "bot lobby: asking for seat #%d", seat);
                log_line(b);
            }
            int ws = -1;
            uint8_t wr = 0;
            if (fetch.wish_answer(&ws, &wr)) {
                std::snprintf(b, sizeof(b), "bot lobby: seat #%d %s", ws + 1, wr == net::kLobbyOk ? "granted" : "refused");
                log_line(b);
            }
            if (r.mission_id && you >= 0 && ready_for != r.mission_id && r.result != net::kLobbyContent) {
                ready_for = r.mission_id;
                fetch.set_ready(true, r.mission_id);
                std::snprintf(b, sizeof(b), "bot lobby: Ready for mission 0x%08x", static_cast<unsigned>(r.mission_id));
                log_line(b);
            }
            const uint32_t launch = r.launch_seq & ~net::kLaunchFlying;
            if ((r.launch_seq & net::kLaunchFlying) && launch != flown && ready_for == r.mission_id && you >= 0) {
                flown = launch;
                std::snprintf(b, sizeof(b), "bot lobby: the host launched (Launch %u); following as seat #%d",
                              static_cast<unsigned>(launch), you + 1);
                log_line(b);
                cfg.host = spec;
                cfg.world_join = true;
                cfg.world_tag = tag;
                net::Seat own;
                if (net::seat_from_byte(r.your_seat, &own)) {
                    cfg.launch.shooter_a = own.flight;
                    cfg.launch.shooter_b = own.member;
                }
                const bot::BotResult res = bot::run_bot(cfg);
                std::snprintf(b, sizeof(b), "bot lobby: the flight ended (code %d); back in the lobby", res.code);
                log_line(b);
                code = res.code;
                break;  // one flight per run
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    fetch.leave(1000);
    fetch.stop();
    log_line("bot lobby: left");
    return code;
}

// --fetch: asks a host for its mission, as the game's join does, and writes DIR\world_fetched.msn and its sidecar.
int run_fetch(const std::string& spec, const std::string& dir, double duration, const std::string& password) {
    namespace net = LazyWorks::SF2Patch::net;
    const size_t colon = spec.rfind(':');
    const int port = colon == std::string::npos ? 0 : std::atoi(spec.c_str() + colon + 1);
    if (colon == std::string::npos || port <= 0 || port > 65535 || dir.empty()) return 1;
    net::MissionFetch fetch;
    const net::AuthClient auth(password);
    const uint32_t tag = (GetTickCount() ^ (GetCurrentProcessId() << 12)) | 1u;
    if (!fetch.start(spec.substr(0, colon).c_str(), static_cast<uint16_t>(port), tag, auth, fetch_log)) return 2;
    const double limit = duration > 0 ? duration : 60.0;
    std::vector<uint8_t> packed, msn;
    net::MissionOfferMsg offer{};
    bool got = false;
    for (int i = 0; i < static_cast<int>(limit * 50) && !g_cancel.load() && !got; ++i) {
        if (fetch.state() != net::MissionFetch::State::Running) break;
        got = fetch.take(&packed, &offer);
        if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    fetch.stop();
    std::string sidecar;
    const char* why = "";
    if (!got) {
        log_line(fetch.wrong_password() ? "bot fetch: the host refused the session password" : "bot fetch: no mission received");
        return 3;
    }
    if (!net::unpack_mission(packed, offer.mission_id, offer.raw_bytes, &sidecar, &msn, &why)) {
        char b[160];
        std::snprintf(b, sizeof(b), "bot fetch: the mission is unusable (%s)", why);
        log_line(b);
        return 3;
    }
    const std::string out = dir + "\\world_fetched.msn";
    if (!write_file(out, msn.data(), msn.size()) || !write_file(sidecar_path(out), sidecar.data(), sidecar.size())) {
        log_line("bot fetch: cannot write the files");
        return 3;
    }
    char b[400];
    std::snprintf(b, sizeof(b), "bot fetch: wrote %s (%zu bytes) and its sidecar; seat %u assigned", out.c_str(),
                  msn.size(), static_cast<unsigned>(offer.seat));
    log_line(b);
    return 0;
}

int main(int argc, char** argv) {
    namespace bot = LazyWorks::SF2Patch::bot;
    bot::BotConfig cfg;
    bot::ServeConfig scfg;
    cfg.log = log_line;
    scfg.log = log_line;
    cfg.cancel = &g_cancel;
    scfg.cancel = &g_cancel;
    const char* log_path = nullptr;
    bool serve = false, script_given = false;
    bot::LaunchScript launch;
    bool station_given = false, effectiveness_given = false;
    bool client_only = false, serve_only = false;  // options of one mode only
    size_t flaks = 0;  // uses of --flak
    double pause_at = -1, pause_for = -1;
    std::string fetch_spec, fetch_out, mission_path, password, lobby_spec;
    uint32_t lobby_content = 0;
    int lobby_seat = 0;
    int gear = -1;  // --gear: -1 not given, 0 up, 1 down
    bool serve_lobby = false, content_given = false, slobby_only = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto val = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        const char* v = nullptr;
        bool ok = true;
        static const char* const kNeedValue[] = {"--host",  "--callsign", "--aircraft", "--script",   "--rate",
                                                 "--duration", "--loss",   "--jitter", "--config", "--gear",   "--log",      "--lag",
                                                 "--offset", "--serve",    "--bind",     "--start",    "--record",
                                                 "--pause-at", "--pause-for", "--mission", "--fetch",
                                                 "--out", "--world", "--world-event", "--seats", "--jet", "--hit", "--launch", "--launch-station", "--launch-effectiveness", "--launch-shooter", "--radar-mode", "--gun-fire", "--flak", "--clock", "--claim", "--building", "--at", "--placed", "--kill-log",
                                                 "--password", "--lobby", "--content", "--seat", "--serve-lobby", "--difficulty", "--pilots-use", "--jet-lock", "--radar-lock", "--launch-end", "--launch-path", "--launch-hit"};
        bool needs_value = false;
        for (const char* o : kNeedValue) needs_value = needs_value || a == o;
        if (needs_value && i + 1 >= argc) {
            std::printf("missing value for %s\n", a.c_str());
            usage();
            return 1;
        }
        if (a == "--drop") {
            cfg.drop = true;
            client_only = true;
        } else if (a == "--world-join") {
            cfg.world_join = true;
            client_only = true;
        } else if (a == "--log-remote") {
            cfg.log_remote = true;
            client_only = true;
        } else if (a == "--help" || a == "-h") {
            usage();
            return 0;
        } else if (a == "--host" && (v = val())) {
            cfg.host = v;
            client_only = true;
        } else if (a == "--serve" && (v = val())) {
            double port = 0;
            ok = to_double(v, &port) && port >= 1 && port <= 65535 && port == std::floor(port);
            scfg.port = static_cast<uint16_t>(port);
            serve = true;
        } else if (a == "--serve-lobby" && (v = val())) {
            double port = 0;
            ok = to_double(v, &port) && port >= 1 && port <= 65535 && port == std::floor(port);
            scfg.port = static_cast<uint16_t>(port);
            serve = serve_lobby = scfg.lobby = true;
        } else if (a == "--difficulty" && (v = val())) {
            double d[11];
            ok = to_doubles(v, d, 11);
            for (int k = 0; ok && k < 11; ++k) {
                ok = d[k] == std::floor(d[k]) && d[k] >= 0 && d[k] <= (k == 0 ? 3 : 2);
                scfg.difficulty[k] = static_cast<uint8_t>(d[k]);
            }
            slobby_only = true;
        } else if (a == "--pilots-use" && (v = val())) {
            ok = (std::strcmp(v, "0") == 0 || std::strcmp(v, "1") == 0);
            scfg.pilots_use = v[0] == '1';
            slobby_only = true;
        } else if (a == "--bind" && (v = val())) {
            scfg.bind = v;
            serve_only = true;
        } else if (a == "--callsign" && (v = val())) {
            cfg.callsign = scfg.callsign = v;
        } else if (a == "--aircraft" && (v = val())) {
            cfg.aircraft = scfg.aircraft = v;
        } else if (a == "--script" && (v = val())) {
            ok = bot::parse_script(v, &cfg.script);
            scfg.script = cfg.script;
            script_given = true;
        } else if (a == "--rate" && (v = val())) {
            ok = to_double(v, &cfg.rate);
            client_only = true;
        } else if (a == "--duration" && (v = val())) {
            ok = to_double(v, &cfg.duration);
            scfg.duration = cfg.duration;
        } else if (a == "--loss" && (v = val())) {
            ok = to_double(v, &cfg.loss_pct);
            client_only = true;
        } else if (a == "--jitter" && (v = val())) {
            ok = to_double(v, &cfg.jitter_ms);
            client_only = true;
        } else if (a == "--config" && (v = val())) {
            char* end = nullptr;
            const unsigned long w = std::strtoul(v, &end, 16);
            ok = end != v && *end == '\0' && (w & ~0xfffful) == 0 && (w & ~0xff48ul) == 0;
            cfg.config = static_cast<uint16_t>(w);
            client_only = true;
        } else if (a == "--gear" && (v = val())) {
            ok = std::strcmp(v, "up") == 0 || std::strcmp(v, "down") == 0;
            gear = v[0] == 'd' ? 1 : 0;
            client_only = true;
        } else if (a == "--lag" && (v = val())) {
            ok = to_double(v, &cfg.lag_ms);
            scfg.lag_ms = cfg.lag_ms;
        } else if (a == "--offset" && (v = val())) {
            ok = to_doubles(v, cfg.offset, 3);
            cfg.offset_set = true;
            client_only = true;
        } else if (a == "--start" && (v = val())) {
            double s[4];
            ok = to_doubles(v, s, 4);
            for (int k = 0; k < 3; ++k) scfg.start[k] = s[k];
            scfg.start_heading = s[3] * 3.14159265358979323846 / 180.0;
            scfg.has_start = true;
            serve_only = true;
        } else if (a == "--record" && (v = val())) {
            const int n = MultiByteToWideChar(CP_ACP, 0, v, -1, nullptr, 0);
            std::wstring w(n > 0 ? static_cast<size_t>(n) : 1, L'\0');
            ok = n > 1 && MultiByteToWideChar(CP_ACP, 0, v, -1, w.data(), n) == n;
            w.resize(n > 0 ? static_cast<size_t>(n - 1) : 0);
            scfg.record_dir = w;
            serve_only = true;
        } else if (a == "--pause-at" && (v = val())) {
            ok = to_double(v, &pause_at) && pause_at >= 0;
            serve_only = true;
        } else if (a == "--pause-for" && (v = val())) {
            ok = to_double(v, &pause_for) && pause_for >= 0;
            serve_only = true;
        } else if (a == "--log" && (v = val())) {
            log_path = v;
        } else if (a == "--mission" && (v = val())) {
            mission_path = v;
            serve_only = true;
        } else if (a == "--world" && (v = val())) {
            if (!load_world(v, &scfg.world, &scfg.key_members)) {
                std::printf("cannot read a world from %s\n", v);
                return 1;
            }
            serve_only = true;
        } else if (a == "--world-event" && (v = val())) {
            bot::ServeConfig::WorldEv e;
            char what[16] = {}, kind = 0;
            unsigned sa = 0, sb = 0;
            if (sscanf_s(v, "%15[a-z],%c,%u,%u,%lf", what, static_cast<unsigned>(sizeof(what)), &kind, 1u, &sa, &sb, &e.at) != 5 || (kind != 'A' && kind != 'G')) {
                ok = false;
            } else {
                e.event = std::strcmp(what, "destroyed") == 0 ? 1 : std::strcmp(what, "awake") == 0 ? 2
                          : std::strcmp(what, "asleep") == 0  ? 3 : 0;
                e.kind = kind == 'A' ? 1 : 2;
                e.a = static_cast<uint16_t>(sa);
                e.b = static_cast<uint16_t>(sb);
                ok = e.event != 0;
                scfg.world_events.push_back(e);
            }
            serve_only = true;
        } else if (a == "--seats" && (v = val())) {
            ok = sscanf_s(v, "%d,%d", &scfg.seat_members, &scfg.host_member) == 2 && scfg.seat_members > 0 &&
                 scfg.host_member >= 0 && scfg.host_member < scfg.seat_members;
            serve_only = true;
        } else if (a == "--hit" && (v = val())) {
            bot::HitScript h;
            ok = bot::parse_hit(v, &h);
            scfg.hit = ok;
            scfg.hit_kind = h.kind;
            scfg.hit_a = h.a;
            scfg.hit_b = h.b;
            scfg.hit_every = h.every;
            serve_only = true;
        } else if (a == "--launch" && (v = val())) {
            ok = bot::parse_launch(v, &launch);
        } else if (a == "--claim" && (v = val())) {
            ok = bot::parse_claim(v, &cfg.claim);
            client_only = true;
        } else if (a == "--building" && (v = val())) {
            ok = bot::parse_building(v, &cfg.building);
            client_only = true;
        } else if (a == "--at" && (v = val())) {
            ok = bot::parse_at(v, cfg.at);
            cfg.has_at = ok;
            client_only = true;
        } else if (a == "--placed" && (v = val())) {
            bot::PlacedDamage p;
            ok = bot::parse_placed(v, &p);
            if (ok) scfg.placed.push_back(p);
            serve_only = true;
        } else if (a == "--kill-log" && (v = val())) {
            bot::KillLogScript k;
            ok = bot::parse_kill_log(v, &k);
            if (ok) scfg.kill_log.push_back(k);
            serve_only = true;
        } else if (a == "--launch-station" && (v = val())) {
            station_given = true;
            launch.auto_station = !std::strcmp(v, "auto");
            double n = 0;
            if (!launch.auto_station) {
                ok = to_double(v, &n) && n >= 0 && n < LazyWorks::SF2Patch::net::kLoadoutStations && n == std::floor(n);
                launch.station = ok ? static_cast<int>(n) : 0;
            }
        } else if (a == "--launch-effectiveness" && (v = val())) {
            effectiveness_given = true;
            double n = 0;
            ok = to_double(v, &n) && (n == 0 || n == 1 || n == 2);
            launch.effectiveness = ok ? static_cast<int>(n) : 2;
        } else if (a == "--launch-shooter" && (v = val())) {
            ok = bot::parse_launch_shooter(v, &launch);
        } else if (a == "--launch-end" && (v = val())) {
            ok = bot::parse_launch_end(v, &scfg.launch_end);
        } else if (a == "--launch-path" && (v = val())) {
            ok = bot::parse_launch_path(v, &scfg.launch_path);
        } else if (a == "--launch-hit" && (v = val())) {
            ok = bot::parse_launch_hit(v, &scfg.launch_hit);
        } else if (a == "--radar-mode" && (v = val())) {
            bot::RadarScript r;
            ok = bot::parse_radar_mode(v, &r);
            if (ok) scfg.radar.push_back(r);
        } else if (a == "--gun-fire" && (v = val())) {
            bot::GunScript g;
            ok = bot::parse_gun_fire(v, &g);
            if (ok) scfg.gun_fire.push_back(g);
        } else if (a == "--flak" && (v = val())) {
            ok = bot::parse_flak(v, &scfg.flak);
            ++flaks;
        } else if (a == "--launch-from" && (v = val())) {
            launch.from = v;
        } else if (a == "--seat-state") {
            scfg.seat_state = true;
            serve_only = true;
        } else if (a == "--clock" && (v = val())) {
            ok = to_double(v, &scfg.clock_start) && scfg.clock_start >= 0;
            scfg.clock = ok;
            serve_only = true;
        } else if (a == "--damage") {
            scfg.damage = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                char kind = 0;
                unsigned da = 0, db = 0;
                ok = sscanf_s(argv[++i], "%c,%u,%u", &kind, 1u, &da, &db) == 3 && (kind == 'A' || kind == 'G');
                scfg.damage_attacker_kind = kind == 'A' ? 1 : 2;
                scfg.damage_attacker_a = static_cast<uint16_t>(da);
                scfg.damage_attacker_b = static_cast<uint16_t>(db);
            }
            serve_only = true;
        } else if (a == "--stores") {
            scfg.stores = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') scfg.stores_weapon = argv[++i];
            serve_only = true;
        } else if (a == "--jet" && (v = val())) {
            ok = bot::parse_jet_script(v, &scfg.jet);
            serve_only = true;
        } else if (a == "--jet-lock" && (v = val())) {
            ok = bot::parse_lock_hold(v, &scfg.jet_lock_hold);
            scfg.jet_lock = ok;
        } else if (a == "--radar-lock" && (v = val())) {
            ok = bot::parse_lock_hold(v, &scfg.radar_lock_hold);
            scfg.radar_lock = ok;
        } else if (a == "--fetch" && (v = val())) {
            fetch_spec = v;
        } else if (a == "--out" && (v = val())) {
            fetch_out = v;
        } else if (a == "--password" && (v = val())) {
            password = v;
        } else if (a == "--lobby" && (v = val())) {
            lobby_spec = v;
        } else if (a == "--content" && (v = val())) {
            char* end = nullptr;
            lobby_content = static_cast<uint32_t>(std::strtoul(v, &end, 16));
            ok = end && end != v && !*end;
            content_given = true;
        } else if (a == "--seat" && (v = val())) {
            lobby_seat = std::atoi(v);
            ok = lobby_seat >= 1 && lobby_seat <= 255;
        } else {
            ok = false;
        }
        if (!ok) {
            std::printf("bad argument: %s\n", a.c_str());
            usage();
            return 1;
        }
    }
    if (gear == 1) cfg.config |= 0x800;
    if (gear == 0) cfg.config &= static_cast<uint16_t>(~0x800);
    if (serve ? client_only : serve_only) {
        std::printf(serve ? "--host, --rate, --loss, --jitter, --config, --gear, --offset, --log-remote, --drop, --at, --claim and --building are client options\n"
                          : "--bind, --start, --record, --pause-*, --placed and --kill-log need --serve\n");
        usage();
        return 1;
    }
    if (!launch.from.empty() && (!launch.on || lobby_spec.empty())) {
        std::printf("--launch-from needs --lobby and --launch\n");
        usage();
        return 1;
    }
    if (station_given && !launch.on) {
        std::printf("--launch-station needs --launch\n");
        usage();
        return 1;
    }
    if (effectiveness_given && !launch.on) {
        std::printf("--launch-effectiveness needs --launch\n");
        usage();
        return 1;
    }
    if (const char* why = bot::launch_shooter_error(launch.shooter.on, launch.on, serve)) {
        std::printf("%s\n", why);
        usage();
        return 1;
    }
    if (const char* why = bot::launch_end_error(scfg.launch_end.on, serve, launch.on && launch.guided,
                                                scfg.launch_end.after, launch.on ? launch.every : 0)) {
        std::printf("%s\n", why);
        usage();
        return 1;
    }
    if (const char* why = bot::launch_path_error(scfg.launch_path.on, serve, launch.on && launch.guided,
                                                 scfg.launch_path.for_s, launch.on ? launch.every : 0)) {
        std::printf("%s\n", why);
        usage();
        return 1;
    }
    if (const char* why = bot::launch_hit_error(scfg.launch_hit.on, serve, launch.on && launch.guided, scfg.launch_end.on,
                                                scfg.launch_path.on, scfg.jet_lock)) {
        std::printf("%s\n", why);
        usage();
        return 1;
    }
    if (const char* why = bot::jet_lock_error(scfg.jet_lock, serve, scfg.jet_lock_hold,
                                              launch.on ? launch.every : 0)) {
        std::printf("%s\n", why);
        usage();
        return 1;
    }
    if (const char* why = bot::radar_lock_error(scfg.radar_lock, serve, launch.shooter.on, scfg.radar_lock_hold,
                                                launch.on ? launch.every : 0)) {
        std::printf("%s\n", why);
        usage();
        return 1;
    }
    if (const char* why = bot::radar_mode_error(scfg.radar.size(), serve)) {
        std::printf("%s\n", why);
        usage();
        return 1;
    }
    if (const char* why = bot::flak_error(flaks, serve)) {
        std::printf("%s\n", why);
        usage();
        return 1;
    }
    if (const char* why = bot::gun_fire_error(scfg.gun_fire.size(), serve)) {
        std::printf("%s\n", why);
        usage();
        return 1;
    }
    if (launch.auto_station && serve) {
        std::printf("--launch-station auto needs --lobby or --world-join\n");
        usage();
        return 1;
    }
    if (launch.on && !serve && lobby_spec.empty() && !(station_given && cfg.world_join)) {
        std::printf("--launch needs --serve, --serve-lobby or --lobby (or --world-join with --launch-station)\n");
        usage();
        return 1;
    }
    if (cfg.claim.on && lobby_spec.empty() && !cfg.world_join) {
        std::printf("--claim needs --lobby or --world-join\n");
        usage();
        return 1;
    }
    if (cfg.building.on && lobby_spec.empty() && !cfg.world_join) {
        std::printf("--building needs --lobby or --world-join\n");
        usage();
        return 1;
    }
    if (cfg.has_at && script_given && cfg.script != bot::Script::Orbit) {
        std::printf("--at flies an orbit: no other --script\n");
        usage();
        return 1;
    }
    if (slobby_only && !serve_lobby) {
        std::printf("--difficulty and --pilots-use need --serve-lobby\n");
        usage();
        return 1;
    }
    if (serve_lobby && (!content_given || mission_path.empty())) {
        std::printf("--serve-lobby needs --content and --mission\n");
        usage();
        return 1;
    }
    if (serve && ((pause_at >= 0) != (pause_for >= 0))) {
        std::printf("--pause-at and --pause-for go together\n");
        usage();
        return 1;
    }
    if (serve && pause_at >= 0) {
        scfg.pause_at = pause_at;
        scfg.pause_for = pause_for;
    }
    if (serve && !script_given) scfg.script = bot::Script::Orbit;
    if ((!lobby_spec.empty() || cfg.has_at) && !script_given) cfg.script = bot::Script::Orbit;  // lobby bots fly, so the host sees States
    cfg.launch = scfg.launch = launch;  // a lobby bot's shooter is its seat (run_lobby)
    scfg.launch.shooter_a = bot::shooter_slot(scfg.hit, scfg.hit_kind, scfg.hit_a);
    if (serve && scfg.script == bot::Script::Formation) {
        std::printf("--serve cannot fly formation: it is the lead\n");
        return 1;
    }
    if (log_path && fopen_s(&g_logfile, log_path, "w") != 0) {
        std::printf("cannot open the log file %s\n", log_path);
        return 1;
    }
    if (password.empty()) {
        char env[128] = {};
        const DWORD n = GetEnvironmentVariableA("LAZYSF2_PASSWORD", env, sizeof(env));
        if (n > 0 && n < sizeof(env)) password = env;
    }
    if (password.empty()) {
        std::printf("a session password is required: --password TEXT or LAZYSF2_PASSWORD\n");
        usage();
        return 1;
    }
    cfg.password = scfg.password = password;
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    int code = 0;
    if (!lobby_spec.empty()) {
        code = run_lobby(lobby_spec, lobby_content, lobby_seat, cfg);
        if (code == 1) usage();
        if (g_logfile) std::fclose(g_logfile);
        g_logfile = nullptr;
        g_done.store(true);
        return code;
    }
    if (!fetch_spec.empty()) {
        code = run_fetch(fetch_spec, fetch_out, cfg.duration, password);
        if (code == 1) usage();
        if (g_logfile) std::fclose(g_logfile);
        g_logfile = nullptr;
        g_done.store(true);
        return code;
    }
    if (!mission_path.empty()) {
        std::vector<uint8_t> msn, side;
        if (!read_file(mission_path, &msn) || !read_file(sidecar_path(mission_path), &side) ||
            !LazyWorks::SF2Patch::net::pack_mission(std::string(side.begin(), side.end()), msn, &scfg.mission,
                                                    &scfg.mission_id, &scfg.mission_raw)) {
            std::printf("cannot read or pack %s and its sidecar\n", mission_path.c_str());
            return 1;
        }
        scfg.seat_flights = LazyWorks::SF2Patch::net::lobby_flights(LazyWorks::SF2Patch::net::friendly_flights(msn));
        scfg.content = lobby_content;
        const size_t slash = mission_path.find_last_of("\\/");
        scfg.mission_name = slash == std::string::npos ? mission_path : mission_path.substr(slash + 1);
    }
    if (serve) {
        code = bot::run_serve(scfg).code;
    } else {
        code = bot::run_bot(cfg).code;
    }
    if (g_logfile) std::fclose(g_logfile);
    g_logfile = nullptr;
    g_done.store(true);
    return code;
}
