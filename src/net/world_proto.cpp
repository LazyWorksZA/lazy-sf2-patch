#include "net/world_proto.h"

#include <miniz.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <cstring>

#include "acmi/ini.h"

namespace LazyWorks::SF2Patch::net {

namespace {

template <class T>
size_t encode_fixed(const T& in, WorldType t, uint8_t* out, size_t cap) {
    if (!out || cap < sizeof(T)) return 0;
    T m = in;
    m.h.magic = kMagic;
    m.h.version = kVersion;
    m.h.type = static_cast<uint8_t>(t);
    std::memcpy(out, &m, sizeof(T));
    return sizeof(T);
}

Status check(const uint8_t* data, size_t len, WorldType t) {
    if (!data || len < sizeof(Header)) return Status::Truncated;
    Header h;
    std::memcpy(&h, data, sizeof(h));
    if (h.magic != kMagic) return Status::BadMagic;
    if (h.version != kVersion) return Status::BadVersion;
    if (h.type != static_cast<uint8_t>(t)) return Status::BadType;
    return Status::Ok;
}

template <class T>
Status decode_fixed(const uint8_t* data, size_t len, WorldType t, T& out) {
    const Status s = check(data, len, t);
    if (s != Status::Ok) return s;
    if (len < sizeof(T)) return Status::Truncated;
    if (len > sizeof(T)) return Status::Oversized;
    std::memcpy(&out, data, sizeof(T));
    return Status::Ok;
}

constexpr uint8_t kKeyKindLast = static_cast<uint8_t>(KeyKind::Placed);

/// A state list: its head (Header, flags, count), then count records.
template <class Head, class Rec>
size_t encode_states(WorldType t, const Rec* r, size_t n, uint8_t flags, size_t max, uint8_t* out, size_t cap) {
    const size_t len = sizeof(Head) + n * sizeof(Rec);
    if (!out || (!r && n) || n > max || cap < len) return 0;
    Head h{};
    h.h = Header{kMagic, kVersion, static_cast<uint8_t>(t)};
    h.flags = flags;
    h.count = static_cast<uint8_t>(n);
    std::memcpy(out, &h, sizeof(h));
    if (n) std::memcpy(out + sizeof(h), r, n * sizeof(Rec));
    return len;
}

template <class Head, class Rec, class Valid>
Status decode_states(WorldType t, const uint8_t* data, size_t len, size_t max, Head& head, const Rec** recs, Valid valid) {
    const Status st = check(data, len, t);
    if (st != Status::Ok) return st;
    if (len < sizeof(Head)) return Status::Truncated;
    Head h;
    std::memcpy(&h, data, sizeof(h));
    if (h.count > max || len != sizeof(Head) + h.count * sizeof(Rec)) return Status::BadLength;
    const auto* r = reinterpret_cast<const Rec*>(data + sizeof(Head));
    for (size_t i = 0; i < h.count; ++i)
        if (!valid(r[i])) return Status::BadType;
    head = h;
    *recs = r;
    return Status::Ok;
}

constexpr char kPackMagic[4] = {'L', 'Z', 'W', 'M'};
constexpr uint32_t kPackVersion = 1;
constexpr size_t kPackHead = 16;

}  // namespace

uint8_t peek_world_type(const uint8_t* data, size_t len) {
    if (!data || len < sizeof(Header)) return 0;
    Header h;
    std::memcpy(&h, data, sizeof(h));
    if (h.magic != kMagic || h.version != kVersion) return 0;
    return h.type >= kWorldTypeFirst && h.type <= kWorldTypeLast ? h.type : 0;
}

size_t encode(const LobbyStatusMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::LobbyStatus, o, c); }
size_t encode(const LobbyRosterMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::LobbyRoster, o, c); }
size_t encode(const LobbyInventoryMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::LobbyInventory, o, c); }
Status decode(const uint8_t* d, size_t n, LobbyInventoryMsg& out) {
    const Status s = decode_fixed(d, n, WorldType::LobbyInventory, out);
    if (s != Status::Ok) return s;
    if (out.count > kInventoryPerChunk || out.total > kMaxInventory || out.first + out.count > out.total || out.tag == 0)
        return Status::BadType;
    for (int i = 0; i < out.count; ++i) {
        if (out.e[i].kind != 'A' && out.e[i].kind != 'G') return Status::BadType;
        out.e[i].name[sizeof(out.e[i].name) - 1] = 0;
    }
    return Status::Ok;
}
Status decode(const uint8_t* d, size_t n, LobbyStatusMsg& out) {
    const Status s = decode_fixed(d, n, WorldType::LobbyStatus, out);
    if (s == Status::Ok) out.callsign[sizeof(out.callsign) - 1] = 0;
    return s;
}
Status decode(const uint8_t* d, size_t n, LobbyRosterMsg& out) {
    const Status s = decode_fixed(d, n, WorldType::LobbyRoster, out);
    if (s != Status::Ok) return s;
    if (out.count > kLobbyRows || out.flight_count > kLobbyFlights) return Status::BadType;
    for (auto& line : out.summary) line[sizeof(line) - 1] = 0;
    for (LobbyRow& r : out.rows) r.callsign[sizeof(r.callsign) - 1] = 0;
    for (int i = 0; i < out.flight_count; ++i) {
        const LobbyFlight& f = out.flights[i];
        if (f.seats < 1 || f.seats > kSeatMembers || f.index >= kSeatFlights) return Status::BadType;
    }
    return Status::Ok;
}

namespace {
bool printable_name(const std::string& n, size_t min_len) {
    if (n.size() < min_len || n.size() > kLoadoutMaxName) return false;
    for (const char c : n)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) return false;
    return true;
}
}  // namespace

size_t encode(const AircraftLoadout& m, uint8_t* out, size_t cap) {
    if (!out || m.flight > kLoadoutMaxFlight || m.member >= kLoadoutMembers || m.stations.size() > kLoadoutStations) return 0;
    size_t need = sizeof(AircraftLoadoutHead);
    int prev = -1;
    for (const LoadoutStation& st : m.stations) {
        if (st.station >= kLoadoutStations || st.station <= prev || st.quantity > kLoadoutMaxQuantity ||
            !printable_name(st.weapon, 1) || !printable_name(st.rack, 0))
            return 0;
        prev = st.station;
        need += sizeof(LoadoutStationHead) + st.weapon.size() + st.rack.size();
    }
    if (need > cap || need > kAircraftLoadoutMax) return 0;
    AircraftLoadoutHead h{};
    h.h = Header{kMagic, kVersion, static_cast<uint8_t>(WorldType::AircraftLoadout)};
    h.mission_id = m.mission_id;
    h.seq = m.seq;
    h.origin = m.origin;
    h.flight_key = m.flight_key;
    h.flight = m.flight;
    h.member = m.member;
    h.epoch = m.epoch;
    h.count = static_cast<uint8_t>(m.stations.size());
    std::memcpy(out, &h, sizeof(h));
    size_t at = sizeof(h);
    for (const LoadoutStation& st : m.stations) {
        const LoadoutStationHead sh{st.station, st.quantity, static_cast<uint8_t>(st.weapon.size()),
                                    static_cast<uint8_t>(st.rack.size())};
        std::memcpy(out + at, &sh, sizeof(sh));
        at += sizeof(sh);
        std::memcpy(out + at, st.weapon.data(), st.weapon.size());
        at += st.weapon.size();
        std::memcpy(out + at, st.rack.data(), st.rack.size());
        at += st.rack.size();
    }
    return at;
}

Status decode(const uint8_t* data, size_t len, AircraftLoadout& out) {
    out = AircraftLoadout{};
    const Status st = check(data, len, WorldType::AircraftLoadout);
    if (st != Status::Ok) return st;
    if (len < sizeof(AircraftLoadoutHead)) return Status::Truncated;
    if (len > kAircraftLoadoutMax) return Status::Oversized;
    AircraftLoadoutHead h;
    std::memcpy(&h, data, sizeof(h));
    if (h.flight > kLoadoutMaxFlight || h.member >= kLoadoutMembers || h.count > kLoadoutStations)
        return Status::BadType;
    AircraftLoadout m;
    m.mission_id = h.mission_id;
    m.seq = h.seq;
    m.origin = h.origin;
    m.flight_key = h.flight_key;
    m.flight = h.flight;
    m.member = h.member;
    m.epoch = h.epoch;
    size_t at = sizeof(h);
    int prev = -1;
    for (int i = 0; i < h.count; ++i) {
        if (len - at < sizeof(LoadoutStationHead)) return Status::Truncated;
        LoadoutStationHead sh;
        std::memcpy(&sh, data + at, sizeof(sh));
        at += sizeof(sh);
        if (sh.station >= kLoadoutStations || sh.station <= prev || sh.quantity > kLoadoutMaxQuantity ||
            sh.weapon_len < 1 || sh.weapon_len > kLoadoutMaxName || sh.rack_len > kLoadoutMaxName)
            return Status::BadType;
        if (len - at < static_cast<size_t>(sh.weapon_len) + sh.rack_len) return Status::Truncated;
        LoadoutStation s;
        s.station = sh.station;
        s.quantity = sh.quantity;
        s.weapon.assign(reinterpret_cast<const char*>(data + at), sh.weapon_len);
        at += sh.weapon_len;
        s.rack.assign(reinterpret_cast<const char*>(data + at), sh.rack_len);
        at += sh.rack_len;
        if (!printable_name(s.weapon, 1) || !printable_name(s.rack, 0)) return Status::BadType;
        prev = sh.station;
        m.stations.push_back(std::move(s));
    }
    if (at != len) return Status::Oversized;
    out = std::move(m);
    return Status::Ok;
}

namespace {
bool printable_text(const std::string& t, size_t max) {
    if (t.size() > max) return false;
    for (const char c : t)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7e) return false;
    return true;
}

bool route_wp_ok(const RouteWaypoint& w) {
    if (w.cmd > kRouteCmdMax || (w.flags & ~(kRouteWpObjective | kRouteWpSetSpeed | kRouteWpSetAlt | kRouteWpInserted))) return false;
    if ((w.src == 0) != ((w.flags & kRouteWpInserted) != 0)) return false;
    return std::isfinite(w.x) && std::isfinite(w.z) && std::isfinite(w.alt) && std::isfinite(w.speed) && std::isfinite(w.loiter);
}

bool route_list_ok(const std::vector<RouteFlight>& l, size_t min_count, size_t* bytes) {
    if (l.size() < min_count || l.size() > static_cast<size_t>(kRouteMaxFlights)) return false;
    for (const RouteFlight& f : l) {
        if (f.wps.size() > static_cast<size_t>(kRouteMaxWaypoints) || !std::isfinite(f.start) || std::isinf(f.tot_target)) return false;
        for (const RouteWaypoint& w : f.wps)
            if (!route_wp_ok(w)) return false;
        *bytes += sizeof(RouteFlightHead) + f.wps.size() * sizeof(RouteWaypointWire);
    }
    return true;
}

void route_put(uint8_t* out, size_t* at, const std::vector<RouteFlight>& l) {
    for (const RouteFlight& f : l) {
        const RouteFlightHead fh{f.section, f.flight_key, f.start, f.tot_target, static_cast<uint8_t>(f.wps.size())};
        std::memcpy(out + *at, &fh, sizeof(fh));
        *at += sizeof(fh);
        for (const RouteWaypoint& w : f.wps) {
            const RouteWaypointWire ww{w.cmd, w.src, w.x, w.z, w.alt, w.speed, w.loiter, w.flags};
            std::memcpy(out + *at, &ww, sizeof(ww));
            *at += sizeof(ww);
        }
    }
}

/// <summary>Reads `count` flights from data[*at..len): Truncated when the bytes run out, BadType for a field out of range.</summary>
Status route_get(const uint8_t* data, size_t len, size_t* at, int count, std::vector<RouteFlight>& out) {
    for (int i = 0; i < count; ++i) {
        if (len - *at < sizeof(RouteFlightHead)) return Status::Truncated;
        RouteFlightHead fh;
        std::memcpy(&fh, data + *at, sizeof(fh));
        *at += sizeof(fh);
        if (fh.count > kRouteMaxWaypoints || !std::isfinite(fh.start) || std::isinf(fh.tot_target)) return Status::BadType;
        if ((len - *at) / sizeof(RouteWaypointWire) < fh.count) return Status::Truncated;
        RouteFlight f;
        f.section = fh.section;
        f.flight_key = fh.flight_key;
        f.start = fh.start;
        f.tot_target = fh.tot_target;
        for (int k = 0; k < fh.count; ++k) {
            RouteWaypointWire ww;
            std::memcpy(&ww, data + *at, sizeof(ww));
            *at += sizeof(ww);
            const RouteWaypoint w{ww.cmd, ww.src, ww.x, ww.z, ww.alt, ww.speed, ww.loiter, ww.flags};
            if (!route_wp_ok(w)) return Status::BadType;
            f.wps.push_back(w);
        }
        out.push_back(std::move(f));
    }
    return Status::Ok;
}
}  // namespace

size_t route_edit_size(const RouteEdit& m) {
    if (static_cast<uint8_t>(m.kind) > static_cast<uint8_t>(RouteKind::LineUp) || !printable_text(m.author, kRouteMaxAuthor) ||
        !printable_text(m.summary, kRouteMaxSummary))
        return 0;
    size_t need = sizeof(RouteEditHead) + m.author.size() + m.summary.size();
    if (!route_list_ok(m.before, 0, &need) || !route_list_ok(m.after, 1, &need)) return 0;
    return need;
}

size_t encode(const RouteEdit& m, uint8_t* out, size_t cap) {
    const size_t need = route_edit_size(m);
    if (!out || need == 0 || need > cap || need > kRouteEditMax) return 0;
    RouteEditHead h{};
    h.h = Header{kMagic, kVersion, static_cast<uint8_t>(WorldType::RouteEdit)};
    h.mission_id = m.mission_id;
    h.seq = m.seq;
    h.base_seq = m.base_seq;
    h.origin = m.origin;
    h.undoes = m.undoes;
    h.epoch = m.epoch;
    h.kind = static_cast<uint8_t>(m.kind);
    h.before_count = static_cast<uint8_t>(m.before.size());
    h.after_count = static_cast<uint8_t>(m.after.size());
    h.author_len = static_cast<uint8_t>(m.author.size());
    h.summary_len = static_cast<uint8_t>(m.summary.size());
    std::memcpy(out, &h, sizeof(h));
    size_t at = sizeof(h);
    std::memcpy(out + at, m.author.data(), m.author.size());
    at += m.author.size();
    std::memcpy(out + at, m.summary.data(), m.summary.size());
    at += m.summary.size();
    route_put(out, &at, m.before);
    route_put(out, &at, m.after);
    return at;
}

Status decode(const uint8_t* data, size_t len, RouteEdit& out) {
    out = RouteEdit{};
    const Status st = check(data, len, WorldType::RouteEdit);
    if (st != Status::Ok) return st;
    if (len < sizeof(RouteEditHead)) return Status::Truncated;
    if (len > kRouteEditMax) return Status::Oversized;
    RouteEditHead h;
    std::memcpy(&h, data, sizeof(h));
    if (h.kind > static_cast<uint8_t>(RouteKind::LineUp) || h.before_count > kRouteMaxFlights || h.after_count < 1 ||
        h.after_count > kRouteMaxFlights || h.author_len > kRouteMaxAuthor || h.summary_len > kRouteMaxSummary)
        return Status::BadType;
    RouteEdit m;
    m.mission_id = h.mission_id;
    m.seq = h.seq;
    m.base_seq = h.base_seq;
    m.origin = h.origin;
    m.undoes = h.undoes;
    m.epoch = h.epoch;
    m.kind = static_cast<RouteKind>(h.kind);
    size_t at = sizeof(h);
    if (len - at < static_cast<size_t>(h.author_len) + h.summary_len) return Status::Truncated;
    m.author.assign(reinterpret_cast<const char*>(data + at), h.author_len);
    at += h.author_len;
    m.summary.assign(reinterpret_cast<const char*>(data + at), h.summary_len);
    at += h.summary_len;
    if (!printable_text(m.author, kRouteMaxAuthor) || !printable_text(m.summary, kRouteMaxSummary)) return Status::BadType;
    if (const Status g = route_get(data, len, &at, h.before_count, m.before); g != Status::Ok) return g;
    if (const Status g = route_get(data, len, &at, h.after_count, m.after); g != Status::Ok) return g;
    if (at != len) return Status::Oversized;
    out = std::move(m);
    return Status::Ok;
}

namespace {
// UTF-8 as parse_ini gives it, cut at a whole character; a control character becomes '?'.
void text_field(const std::string& in, char* out, size_t cap) {
    size_t k = 0;
    for (size_t i = 0; i < in.size();) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        size_t n = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 1;
        if (i + n > in.size()) n = 1;
        for (size_t j = 1; j < n; ++j)
            if ((static_cast<unsigned char>(in[i + j]) & 0xc0) != 0x80) n = 1;
        const bool bad = c < 0x20 || c == 0x7f || (n == 1 && c >= 0x80);
        if (k + (bad ? 1 : n) + 1 > cap) break;
        if (bad) out[k++] = '?';
        else for (size_t j = 0; j < n; ++j) out[k++] = in[i + j];
        i += n;
    }
    while (k > 0 && out[k - 1] == ' ') --k;
    out[k] = 0;
}
}  // namespace

std::vector<SeatFlight> friendly_flights(const std::vector<uint8_t>& msn, size_t* left_out) {
    if (left_out) *left_out = 0;
    std::vector<SeatFlight> out;
    const acmi::Ini ini = acmi::parse_ini(msn.data(), msn.size());
    int index = 0;
    for (const acmi::IniSection& s : ini.sections) {
        if (s.name.rfind("aircraftmission", 0) != 0) continue;
        const int i = index++;
        std::string name, align, size, type, task, base, loadout, start;
        auto first = [](std::string& dst, const std::string& v) {
            if (dst.empty()) dst = v;
        };
        for (const auto& kv : s.items) {
            if (kv.first == "name") first(name, kv.second);
            if (kv.first == "alignment" && align.empty()) align = acmi::to_lower_ascii(kv.second);
            if (kv.first == "size") first(size, kv.second);
            if (kv.first == "aircrafttype") first(type, kv.second);
            if (kv.first == "missiontype") first(task, kv.second);
            if (kv.first == "basearea") first(base, kv.second);
            if (kv.first == "loadout") first(loadout, kv.second);
            if (kv.first == "starttime") first(start, kv.second);
        }
        if (align != "friendly") continue;
        if (i >= kSeatFlights) {
            if (left_out) ++*left_out;
            continue;
        }
        SeatFlight f;
        f.index = i;
        f.members = size.empty() ? 1 : std::atoi(size.c_str());
        if (f.members < 1) continue;
        size_t k = 0;
        for (char c : name)
            if (k + 1 < sizeof(f.callsign) && static_cast<unsigned char>(c) >= 0x20 && static_cast<unsigned char>(c) < 0x7f)
                f.callsign[k++] = c;
        f.callsign[k] = 0;
        text_field(type, f.aircraft, sizeof(f.aircraft));
        text_field(task, f.task, sizeof(f.task));
        text_field(base, f.base, sizeof(f.base));
        text_field(loadout, f.loadout, sizeof(f.loadout));
        f.start = static_cast<int>(std::strtod(start.c_str(), nullptr));
        out.push_back(f);
    }
    return out;
}

std::vector<uint8_t> flight_seats(const std::vector<SeatFlight>& flights) {
    std::vector<uint8_t> out;
    for (const SeatFlight& f : flights)
        for (int m = 0; m < f.members && m < kSeatMembers; ++m) {
            const int s = seat_of(f.index, m);
            if (s >= 0) out.push_back(static_cast<uint8_t>(s));
        }
    return out;
}

namespace {
const LobbyFlight* flight_of(int seat, const LobbyFlight* flights, size_t n, Seat* s) {
    if (seat < 0 || !seat_from_byte(seat_wire(seat), s)) return nullptr;
    for (size_t i = 0; i < n; ++i)
        if (flights[i].index == s->flight) return &flights[i];
    return nullptr;
}
}  // namespace

std::string seat_label(int seat, const SeatFlight* flights, size_t n) {
    Seat s;
    if (seat < 0 || !seat_from_byte(seat_wire(seat), &s)) return "-";
    const SeatFlight* f = nullptr;
    for (size_t i = 0; i < n && !f; ++i)
        if (flights[i].index == s.flight) f = &flights[i];
    char b[32];
    if (!f) {
        std::snprintf(b, sizeof(b), "#%d", seat + 1);
    } else {
        std::snprintf(b, sizeof(b), "%s 1-%d", f->callsign[0] ? f->callsign : "FLIGHT", s.member + 1);
    }
    return b;
}

bool seat_open(int seat, const LobbyFlight* flights, size_t n) {
    Seat s;
    const LobbyFlight* f = flight_of(seat, flights, n, &s);
    return f && s.member < f->seats && !(f->dead & (1u << s.member));
}

size_t encode(const MissionRequestMsg& m, uint8_t* o, size_t c) {
    return encode_fixed(m, WorldType::MissionRequest, o, c);
}
size_t encode(const MissionOfferMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::MissionOffer, o, c); }
size_t encode(const WorldSnapshotMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::WorldSnapshot, o, c); }
Status decode(const uint8_t* d, size_t n, WorldSnapshotMsg& out) { return decode_fixed(d, n, WorldType::WorldSnapshot, out); }
size_t encode(const WeaponLaunchMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::WeaponLaunch, o, c); }
Status decode(const uint8_t* d, size_t n, WeaponLaunchMsg& out) {
    const Status s = decode_fixed(d, n, WorldType::WeaponLaunch, out);
    if (s == Status::Ok) out.weapon[sizeof(out.weapon) - 1] = '\0';
    return s;
}
size_t encode(const MissileEndMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::MissileEnd, o, c); }
Status decode(const uint8_t* d, size_t n, MissileEndMsg& out) {
    MissileEndMsg m;
    const Status s = decode_fixed(d, n, WorldType::MissileEnd, m);
    if (s != Status::Ok) return s;
    if (m.kind > kEndSelfDestruct || m.near_kind > static_cast<uint8_t>(KeyKind::Placed)) return Status::BadType;
    out = m;
    return Status::Ok;
}
size_t encode(const SeatStateMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::SeatState, o, c); }
Status decode(const uint8_t* d, size_t n, SeatStateMsg& out) {
    SeatStateMsg m;
    const Status s = decode_fixed(d, n, WorldType::SeatState, m);
    if (s != Status::Ok) return s;
    if (m.n > 12) return Status::BadType;
    out = m;
    return Status::Ok;
}
size_t encode(const MissionClockMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::MissionClock, o, c); }
Status decode(const uint8_t* d, size_t n, MissionClockMsg& out) { return decode_fixed(d, n, WorldType::MissionClock, out); }
size_t encode(const WorldEndMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::WorldEnd, o, c); }
Status decode(const uint8_t* d, size_t n, WorldEndMsg& out) { return decode_fixed(d, n, WorldType::WorldEnd, out); }
size_t encode(const DamageStateMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::DamageState, o, c); }
Status decode(const uint8_t* d, size_t n, DamageStateMsg& out) {
    DamageStateMsg m;
    const Status s = decode_fixed(d, n, WorldType::DamageState, m);
    if (s != Status::Ok) return s;
    if (m.level > 5 || m.components > 64 || m.systems > 64) return Status::BadType;
    out = m;
    return Status::Ok;
}
size_t encode(const CountermeasureMsg& m, uint8_t* o, size_t c) {
    return encode_fixed(m, WorldType::Countermeasure, o, c);
}
Status decode(const uint8_t* d, size_t n, CountermeasureMsg& out) {
    return decode_fixed(d, n, WorldType::Countermeasure, out);
}
size_t encode(const LoadoutMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::Loadout, o, c); }
Status decode(const uint8_t* d, size_t n, LoadoutMsg& out) {
    LoadoutMsg m;
    const Status s = decode_fixed(d, n, WorldType::Loadout, m);
    if (s != Status::Ok) return s;
    if (m.parts == 0 || m.part >= m.parts || m.n > kLoadoutPart) return Status::BadType;
    out = m;
    return Status::Ok;
}
size_t encode(const ConsumablesMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::Consumables, o, c); }
Status decode(const uint8_t* d, size_t n, ConsumablesMsg& out) {
    ConsumablesMsg m;
    const Status s = decode_fixed(d, n, WorldType::Consumables, m);
    if (s != Status::Ok) return s;
    if (m.guns > 4) return Status::BadType;
    out = m;
    return Status::Ok;
}
size_t encode_hit(const HitMsg& m, WorldType t, uint8_t* o, size_t c) {
    if (t != WorldType::HitClaim && t != WorldType::HitApply) return 0;
    return encode_fixed(m, t, o, c);
}
Status decode_hit(const uint8_t* d, size_t n, WorldType t, HitMsg& out) {
    if (t != WorldType::HitClaim && t != WorldType::HitApply) return Status::BadType;
    HitMsg m;
    const Status s = decode_fixed(d, n, t, m);
    if (s != Status::Ok) return s;
    if (m.slot < 4 || m.slot > 6) return Status::BadType;
    out = m;
    return Status::Ok;
}
size_t encode(const BuildingHitMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::BuildingHit, o, c); }
Status decode(const uint8_t* d, size_t n, BuildingHitMsg& out) {
    BuildingHitMsg m;
    const Status s = decode_fixed(d, n, WorldType::BuildingHit, m);
    if (s != Status::Ok) return s;
    if (m.kind > 1) return Status::BadType;
    out = m;
    return Status::Ok;
}
size_t encode(const LogEntryMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::LogEntry, o, c); }
Status decode(const uint8_t* d, size_t n, LogEntryMsg& out) {
    LogEntryMsg m;
    const Status s = decode_fixed(d, n, WorldType::LogEntry, m);
    if (s != Status::Ok) return s;
    if ((m.event != 1 && m.event != 2 && m.event != 10) || m.shooter_kind > kKeyKindLast || m.victim_kind == 0 ||
        m.victim_kind > kKeyKindLast || m.weapon_kind > 2 || !std::memchr(m.weapon, 0, sizeof(m.weapon)) ||
        !printable_name(m.weapon, 0))
        return Status::BadType;
    out = m;
    return Status::Ok;
}
size_t encode(const AvatarStateMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::AvatarState, o, c); }
size_t encode(const JetAnimMsg& m, uint8_t* o, size_t c) { return encode_fixed(m, WorldType::JetAnim, o, c); }
Status decode(const uint8_t* d, size_t n, JetAnimMsg& out) {
    JetAnimMsg m;
    const Status s = decode_fixed(d, n, WorldType::JetAnim, m);
    if (s != Status::Ok) return s;
    if (m.engine_count > 8 || (m.flags & ~(kAnimGun1 | kAnimGun2 | kAnimLook)) ||
        (m.config & ~kAvatarConfigMask) || (!(m.flags & kAnimLook) && (m.look_yaw || m.look_pitch)))
        return Status::BadType;
    out = m;
    return Status::Ok;
}
Status decode(const uint8_t* d, size_t n, AvatarStateMsg& out) { return decode_fixed(d, n, WorldType::AvatarState, out); }
Status decode(const uint8_t* d, size_t n, MissionRequestMsg& out) {
    return decode_fixed(d, n, WorldType::MissionRequest, out);
}
Status decode(const uint8_t* d, size_t n, MissionOfferMsg& out) {
    return decode_fixed(d, n, WorldType::MissionOffer, out);
}

size_t encode_mission_chunk(uint32_t mission_id, uint16_t index, const uint8_t* packed, size_t n, uint8_t* out,
                            size_t cap) {
    const size_t off = static_cast<size_t>(index) * kMissionChunkData;
    if (!out || !packed || off >= n) return 0;
    const size_t len = n - off < kMissionChunkData ? n - off : kMissionChunkData;
    if (cap < sizeof(MissionChunkHead) + len) return 0;
    MissionChunkHead h{};
    h.h.magic = kMagic;
    h.h.version = kVersion;
    h.h.type = static_cast<uint8_t>(WorldType::MissionChunk);
    h.mission_id = mission_id;
    h.index = index;
    h.len = static_cast<uint16_t>(len);
    std::memcpy(out, &h, sizeof(h));
    std::memcpy(out + sizeof(h), packed + off, len);
    return sizeof(h) + len;
}

Status decode_mission_chunk(const uint8_t* data, size_t len, MissionChunkHead& head, const uint8_t** payload) {
    const Status s = check(data, len, WorldType::MissionChunk);
    if (s != Status::Ok) return s;
    if (len < sizeof(MissionChunkHead)) return Status::Truncated;
    MissionChunkHead h;
    std::memcpy(&h, data, sizeof(h));
    if (h.len == 0 || h.len > kMissionChunkData) return Status::Oversized;
    if (len < sizeof(h) + h.len) return Status::Truncated;
    if (len > sizeof(h) + h.len) return Status::Oversized;
    head = h;
    *payload = data + sizeof(h);
    return Status::Ok;
}

bool pack_mission(const std::string& sidecar, const std::vector<uint8_t>& msn, std::vector<uint8_t>* packed,
                  uint32_t* id, uint32_t* raw) {
    const size_t total = kPackHead + sidecar.size() + msn.size();
    if (total > kMissionMaxRaw) return false;
    std::vector<uint8_t> plain(total);
    const uint32_t head[3] = {kPackVersion, static_cast<uint32_t>(sidecar.size()), static_cast<uint32_t>(msn.size())};
    std::memcpy(plain.data(), kPackMagic, 4);
    std::memcpy(plain.data() + 4, head, sizeof(head));
    if (!sidecar.empty()) std::memcpy(plain.data() + kPackHead, sidecar.data(), sidecar.size());
    if (!msn.empty()) std::memcpy(plain.data() + kPackHead + sidecar.size(), msn.data(), msn.size());
    mz_ulong cap = mz_compressBound(static_cast<mz_ulong>(total));
    std::vector<uint8_t> out(cap);
    if (mz_compress2(out.data(), &cap, plain.data(), static_cast<mz_ulong>(total), MZ_BEST_COMPRESSION) != MZ_OK)
        return false;
    if (cap > kMissionMaxPacked) return false;
    out.resize(cap);
    *id = static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, out.data(), out.size()));
    if (*id == 0) *id = 1;  // 0 means "none" in a MissionRequest
    *raw = static_cast<uint32_t>(total);
    *packed = std::move(out);
    return true;
}

bool unpack_mission(const std::vector<uint8_t>& packed, uint32_t id, uint32_t raw, std::string* sidecar,
                    std::vector<uint8_t>* msn, const char** why) {
    uint32_t crc = static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, packed.data(), packed.size()));
    if (crc == 0) crc = 1;
    if (crc != id) return *why = "CRC mismatch", false;
    if (raw < kPackHead || raw > kMissionMaxRaw) return *why = "bad unpacked size", false;
    std::vector<uint8_t> plain(raw);
    mz_ulong got = raw;
    if (mz_uncompress(plain.data(), &got, packed.data(), static_cast<mz_ulong>(packed.size())) != MZ_OK || got != raw)
        return *why = "does not inflate to the offered size", false;
    uint32_t head[3];
    std::memcpy(head, plain.data() + 4, sizeof(head));
    if (std::memcmp(plain.data(), kPackMagic, 4) != 0 || head[0] != kPackVersion)
        return *why = "not a mission package (magic or version)", false;
    if (static_cast<uint64_t>(head[1]) + head[2] + kPackHead != raw) return *why = "inconsistent part sizes", false;
    sidecar->assign(reinterpret_cast<const char*>(plain.data() + kPackHead), head[1]);
    msn->assign(plain.begin() + kPackHead + head[1], plain.end());
    return true;
}

namespace {
template <typename T>
T clamp_round(double v, double scale) {
    if (!std::isfinite(v)) return 0;
    const double x = std::round(v * scale);
    const double lo = static_cast<double>(std::numeric_limits<T>::min()), hi = static_cast<double>(std::numeric_limits<T>::max());
    return static_cast<T>(x < lo ? lo : x > hi ? hi : x);
}
constexpr double kPi = 3.14159265358979323846;
constexpr double kPos2Scale = 256.0;
constexpr double kPosScale = 100.0, kVelScale = 20.0, kRateScale = 1000.0, kAngScale = 65536.0 / (2.0 * kPi);

int16_t quantise_angle(double a) {
    if (!std::isfinite(a)) return 0;
    double t = std::fmod(a, 2.0 * kPi);
    if (t >= kPi) t -= 2.0 * kPi;
    if (t < -kPi) t += 2.0 * kPi;
    long v = std::lround(t * kAngScale);
    if (v > 32767) v -= 65536;  // pi itself wraps to -pi
    return static_cast<int16_t>(v);
}

template <class Head, class Rec>
size_t encode_batch(WorldType t, uint32_t seq, uint32_t host_ms, const Rec* r, size_t n, size_t max, uint8_t* out,
                    size_t cap) {
    if (!out || !r || n == 0 || n > max || cap < sizeof(Head) + n * sizeof(Rec)) return 0;
    Head h{};
    h.h.magic = kMagic;
    h.h.version = kVersion;
    h.h.type = static_cast<uint8_t>(t);
    h.seq = seq;
    h.host_ms = host_ms;
    h.count = static_cast<uint8_t>(n);
    std::memcpy(out, &h, sizeof(h));
    std::memcpy(out + sizeof(h), r, n * sizeof(Rec));
    return sizeof(h) + n * sizeof(Rec);
}

template <class Head, class Rec>
Status decode_batch(WorldType t, const uint8_t* data, size_t len, size_t max, Head& head, const Rec** recs) {
    const Status s = check(data, len, t);
    if (s != Status::Ok) return s;
    if (len < sizeof(Head)) return Status::Truncated;
    Head h;
    std::memcpy(&h, data, sizeof(h));
    if (h.count == 0 || h.count > max) return Status::Oversized;
    const size_t want = sizeof(Head) + h.count * sizeof(Rec);
    if (len < want) return Status::Truncated;
    if (len > want) return Status::Oversized;
    head = h;
    *recs = reinterpret_cast<const Rec*>(data + sizeof(Head));  // packed: byte alignment
    return Status::Ok;
}
}  // namespace

void quantise(const ObjPose& p, WorldObjState* q) {
    for (int i = 0; i < 3; ++i) {
        q->pos[i] = clamp_round<int32_t>(p.pos[i], kPosScale);
        q->vel[i] = clamp_round<int16_t>(p.vel[i], kVelScale);
        q->ang[i] = quantise_angle(p.ang[i]);
        q->rates[i] = clamp_round<int16_t>(p.rates[i], kRateScale);
    }
}

void dequantise(const WorldObjState& q, ObjPose* p) {
    for (int i = 0; i < 3; ++i) {
        p->pos[i] = q.pos[i] / kPosScale;
        p->vel[i] = static_cast<float>(q.vel[i] / kVelScale);
        p->ang[i] = static_cast<float>(q.ang[i] / kAngScale);
        p->rates[i] = static_cast<float>(q.rates[i] / kRateScale);
    }
}

void quantise(const ObjPose& p, WorldObjState2* q) {
    for (int i = 0; i < 3; ++i) {
        q->pos[i] = clamp_round<int32_t>(p.pos[i], kPos2Scale);
        q->vel[i] = clamp_round<int16_t>(p.vel[i], kVelScale);
        q->ang[i] = quantise_angle(p.ang[i]);
    }
}

void dequantise(const WorldObjState2& q, ObjPose* p) {
    for (int i = 0; i < 3; ++i) {
        p->pos[i] = q.pos[i] / kPos2Scale;
        p->vel[i] = static_cast<float>(q.vel[i] / kVelScale);
        p->ang[i] = static_cast<float>(q.ang[i] / kAngScale);
        p->rates[i] = 0.0f;
    }
}

size_t encode_world_states(uint32_t seq, uint32_t host_ms, uint8_t table, const WorldObjState2* s, size_t n, uint8_t* out,
                           size_t cap) {
    const size_t len = encode_batch<WorldStatesHead>(WorldType::WorldStates, seq, host_ms, s, n, kWorldStatesMax, out, cap);
    if (len) out[offsetof(WorldStatesHead, table)] = table;
    return len;
}
Status decode_world_states(const uint8_t* data, size_t len, WorldStatesHead& head, const WorldObjState2** states) {
    return decode_batch(WorldType::WorldStates, data, len, kWorldStatesMax, head, states);
}

size_t encode_key_table_part(uint32_t mission_id, uint8_t table, uint8_t part, uint8_t parts, const WorldKeySlot* s,
                             size_t n, uint8_t* out, size_t cap) {
    const size_t len = sizeof(WorldKeyTableHead) + n * sizeof(WorldKeySlot);
    if (!out || !s || n == 0 || n > kKeySlotsPerPart || parts == 0 || parts > kKeyTableMaxParts || part >= parts || cap < len)
        return 0;
    WorldKeyTableHead h{};
    h.h = Header{kMagic, kVersion, static_cast<uint8_t>(WorldType::WorldKeyTable)};
    h.mission_id = mission_id;
    h.table = table;
    h.part = part;
    h.parts = parts;
    h.count = static_cast<uint8_t>(n);
    std::memcpy(out, &h, sizeof(h));
    std::memcpy(out + sizeof(h), s, n * sizeof(WorldKeySlot));
    return len;
}
Status decode_key_table_part(const uint8_t* data, size_t len, WorldKeyTableHead& head, const WorldKeySlot** slots) {
    const Status st = check(data, len, WorldType::WorldKeyTable);
    if (st != Status::Ok) return st;
    if (len < sizeof(WorldKeyTableHead)) return Status::Truncated;
    WorldKeyTableHead h;
    std::memcpy(&h, data, sizeof(h));
    if (h.count == 0 || h.count > kKeySlotsPerPart || h.parts == 0 || h.parts > kKeyTableMaxParts || h.part >= h.parts)
        return Status::Oversized;
    const size_t want = sizeof(WorldKeyTableHead) + h.count * sizeof(WorldKeySlot);
    if (len < want) return Status::Truncated;
    if (len > want) return Status::Oversized;
    head = h;
    *slots = reinterpret_cast<const WorldKeySlot*>(data + sizeof(WorldKeyTableHead));
    return Status::Ok;
}
size_t encode_missile_path(uint32_t host_ms, const MissilePathRec* r, size_t n, uint8_t* out, size_t cap) {
    const size_t len = sizeof(MissilePathHead) + n * sizeof(MissilePathRec);
    if (!out || !r || n == 0 || n > kMissilePathMax || cap < len) return 0;
    const MissilePathHead h{Header{kMagic, kVersion, static_cast<uint8_t>(WorldType::MissilePath)}, host_ms,
                            static_cast<uint8_t>(n)};
    std::memcpy(out, &h, sizeof(h));
    std::memcpy(out + sizeof(h), r, n * sizeof(MissilePathRec));
    return len;
}
Status decode_missile_path(const uint8_t* data, size_t len, MissilePathHead& head, const MissilePathRec** recs) {
    return decode_batch(WorldType::MissilePath, data, len, kMissilePathMax, head, recs);
}
bool quantise_flak(uint32_t gun, const double pos[3], double delay_s, FlakBurstRec* out) {
    if (gun >= 0x8000 || !std::isfinite(delay_s) || !std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]))
        return false;
    out->gun = static_cast<uint16_t>(gun);
    out->delay_ms = clamp_round<uint16_t>(delay_s, 1000.0);
    for (int i = 0; i < 3; ++i) out->pos[i] = clamp_round<int32_t>(pos[i], kPosScale);
    return true;
}
size_t encode_flak_bursts(uint32_t host_ms, const FlakBurstRec* r, size_t n, uint8_t* out, size_t cap) {
    const size_t len = sizeof(FlakBurstsHead) + n * sizeof(FlakBurstRec);
    if (!out || !r || n == 0 || n > kFlakBurstsMax || cap < len) return 0;
    const FlakBurstsHead h{Header{kMagic, kVersion, static_cast<uint8_t>(WorldType::FlakBursts)}, host_ms,
                           static_cast<uint8_t>(n)};
    std::memcpy(out, &h, sizeof(h));
    std::memcpy(out + sizeof(h), r, n * sizeof(FlakBurstRec));
    return len;
}
Status decode_flak_bursts(const uint8_t* data, size_t len, FlakBurstsHead& head, const FlakBurstRec** recs) {
    FlakBurstsHead h{};
    const FlakBurstRec* r = nullptr;
    const Status s = decode_batch(WorldType::FlakBursts, data, len, kFlakBurstsMax, h, &r);
    if (s != Status::Ok) return s;
    for (size_t i = 0; i < h.count; ++i)
        if (r[i].gun >= 0x8000) return Status::BadType;
    head = h;
    *recs = r;
    return Status::Ok;
}
size_t encode_radar_states(const RadarStateRec* r, size_t n, uint8_t flags, uint8_t* out, size_t cap) {
    return encode_states<RadarStatesHead>(WorldType::RadarStates, r, n, flags, kRadarStatesMax, out, cap);
}
Status decode_radar_states(const uint8_t* data, size_t len, RadarStatesHead& head, const RadarStateRec** recs) {
    return decode_states(WorldType::RadarStates, data, len, kRadarStatesMax, head, recs, [](const RadarStateRec& r) {
        return r.radar_kind != 0 && r.radar_kind <= kKeyKindLast && r.mode <= 4 && r.target_kind <= kKeyKindLast;
    });
}
size_t encode_gun_states(const GunStateRec* r, size_t n, uint8_t flags, uint8_t* out, size_t cap) {
    return encode_states<GunStatesHead>(WorldType::GunStates, r, n, flags, kGunStatesMax, out, cap);
}
Status decode_gun_states(const uint8_t* data, size_t len, GunStatesHead& head, const GunStateRec** recs) {
    return decode_states(WorldType::GunStates, data, len, kGunStatesMax, head, recs, [](const GunStateRec& r) {
        return r.shooter_kind != 0 && r.shooter_kind <= kKeyKindLast && r.firing <= 1 && r.target_kind <= kKeyKindLast;
    });
}
size_t encode_world_events(uint32_t seq, uint32_t host_ms, const WorldEventRec* e, size_t n, uint8_t* out, size_t cap) {
    return encode_batch<WorldEventsHead>(WorldType::WorldEvents, seq, host_ms, e, n, kWorldEventsMax, out, cap);
}
Status decode_world_events(const uint8_t* data, size_t len, WorldEventsHead& head, const WorldEventRec** events) {
    return decode_batch(WorldType::WorldEvents, data, len, kWorldEventsMax, head, events);
}

bool MissionAssembly::begin(const MissionOfferMsg& offer) {
    *this = MissionAssembly{};
    if (offer.status != kOfferOk || offer.packed_bytes == 0 || offer.packed_bytes > kMissionMaxPacked ||
        offer.raw_bytes > kMissionMaxRaw || offer.chunk_bytes != kMissionChunkData ||
        offer.chunk_count != mission_chunk_count(offer.packed_bytes))
        return false;
    offer_ = offer;
    count_ = offer.chunk_count;
    bytes_.assign(offer.packed_bytes, 0);
    got_.assign(count_, 0);
    active_ = true;
    return true;
}

MissionAssembly::Add MissionAssembly::add(const MissionChunkHead& head, const uint8_t* payload) {
    if (!active_ || head.mission_id != offer_.mission_id || head.index >= count_) return Add::Bad;
    const size_t off = static_cast<size_t>(head.index) * kMissionChunkData;
    const size_t want = bytes_.size() - off < kMissionChunkData ? bytes_.size() - off : kMissionChunkData;
    if (head.len != want) return Add::Bad;
    if (got_[head.index]) return Add::Duplicate;
    std::memcpy(bytes_.data() + off, payload, want);
    got_[head.index] = 1;
    return ++have_ == count_ ? Add::Done : Add::Ok;
}

namespace {
int32_t q_i32(double v, double scale) {
    if (!(v == v)) return 0;
    const double q = std::floor(v * scale + 0.5);
    if (q >= 2147483647.0) return std::numeric_limits<int32_t>::max();
    if (q <= -2147483648.0) return std::numeric_limits<int32_t>::min();
    return static_cast<int32_t>(q);
}
int16_t q_i16(double v, double scale) {
    const int32_t q = q_i32(v, scale);
    return static_cast<int16_t>(q > 32767 ? 32767 : (q < -32767 ? -32767 : q));
}
/// An angle in radians as a modular 16-bit count of 2*pi/65536.
int16_t q_angle(double a) {
    if (!(a == a) || a > 1e6 || a < -1e6) return 0;
    const double turns = a / (2.0 * 3.14159265358979323846);
    const double frac = turns - std::floor(turns);  // [0,1)
    const auto u = static_cast<uint32_t>(std::floor(frac * 65536.0 + 0.5)) & 0xffffu;
    return static_cast<int16_t>(static_cast<uint16_t>(u));
}
float angle_of(int16_t q) { return static_cast<float>(q * (2.0 * 3.14159265358979323846 / 65536.0)); }
}  // namespace

namespace {
bool frame_valid(const JetFrame& f) {
    if (f.flags & ~kFrameKnownFlags) return false;
    if (((f.flags >> kFrameCountShift) & 0xf) > 8) return false;
    if (f.config & ~kAvatarConfigMask) return false;
    return (f.flags & kFrameLook) || (!f.look_yaw && !f.look_pitch);
}
}  // namespace

size_t encode(const JetFrame& m, uint8_t* o, size_t c) {
    if (!o || c < kJetFrameWire) return 0;
    const Header h{kMagic, kVersion, static_cast<uint8_t>(WorldType::JetFrame)};
    std::memcpy(o, &h, sizeof(h));
    std::memcpy(o + sizeof(h), &m, sizeof(m));
    return kJetFrameWire;
}

Status decode(const uint8_t* d, size_t n, JetFrame& out) {
    if (!d || n != kJetFrameWire) return Status::BadLength;
    const Status s = check(d, n, WorldType::JetFrame);
    if (s != Status::Ok) return s;
    JetFrame f;
    std::memcpy(&f, d + sizeof(Header), sizeof(f));
    if (!frame_valid(f)) return Status::BadType;
    out = f;
    return Status::Ok;
}

size_t encode_peer_frames(uint16_t seq, uint32_t host_ms, const JetFrame* frames, size_t n, uint8_t* o, size_t c) {
    if (!o || !frames || n == 0 || n > kPeerFramesMax || c < kPeerFramesHeadWire + n * sizeof(JetFrame)) return 0;
    const Header h{kMagic, kVersion, static_cast<uint8_t>(WorldType::PeerFrames)};
    const PeerFramesHead ph{seq, host_ms, static_cast<uint8_t>(n)};
    std::memcpy(o, &h, sizeof(h));
    std::memcpy(o + sizeof(h), &ph, sizeof(ph));
    std::memcpy(o + kPeerFramesHeadWire, frames, n * sizeof(JetFrame));
    return kPeerFramesHeadWire + n * sizeof(JetFrame);
}

Status decode(const uint8_t* d, size_t n, PeerFrames& out) {
    if (!d || n < kPeerFramesHeadWire) return Status::BadLength;
    const Status s = check(d, n, WorldType::PeerFrames);
    if (s != Status::Ok) return s;
    PeerFramesHead ph;
    std::memcpy(&ph, d + sizeof(Header), sizeof(ph));
    if (ph.count == 0 || ph.count > kPeerFramesMax || n != kPeerFramesHeadWire + ph.count * sizeof(JetFrame))
        return Status::BadLength;
    PeerFrames r;
    r.seq = ph.seq;
    r.host_ms = ph.host_ms;
    r.count = ph.count;
    std::memcpy(r.frames, d + kPeerFramesHeadWire, ph.count * sizeof(JetFrame));
    for (size_t i = 0; i < ph.count; ++i)
        if (!frame_valid(r.frames[i])) return Status::BadType;
    out = r;
    return Status::Ok;
}

JetFrame frame_pack(const StateMsg& s, const JetAnimMsg& a) {
    JetFrame f{};
    f.peer = static_cast<uint8_t>(s.client_id);
    f.seq = static_cast<uint16_t>(s.seq);
    f.ms = (s.game_time == s.game_time && s.game_time > -1e12 && s.game_time < 1e12)
               ? static_cast<uint32_t>(static_cast<uint64_t>(static_cast<int64_t>(std::floor(s.game_time * 1000.0 + 0.5))))
               : 0;
    for (int i = 0; i < 3; ++i) {
        f.pos[i] = q_i32(s.pos[i], 256.0);
        f.vel[i] = q_i16(s.vel[i], 32.0);
        f.att[i] = q_angle(s.ang[i]);
        f.rates[i] = q_i16(s.rates[i], 1000.0);
    }
    std::memcpy(f.axis, a.axis, sizeof(f.axis));
    f.throttle = a.throttle;
    f.engines = a.engines;
    const uint8_t count = a.engine_count > 8 ? 8 : a.engine_count;
    f.flags = static_cast<uint8_t>((a.flags & (kAnimGun1 | kAnimGun2 | kAnimLook)) | (count << kFrameCountShift));
    f.config = a.config & kAvatarConfigMask;
    if (a.flags & kAnimLook) {
        f.look_yaw = a.look_yaw;
        f.look_pitch = a.look_pitch;
    }
    return f;
}

double frame_time(uint32_t ms, double ref_time) {
    const auto ref_ms = static_cast<int64_t>(std::floor(ref_time * 1000.0 + 0.5));
    const auto diff = static_cast<int32_t>(ms - static_cast<uint32_t>(static_cast<uint64_t>(ref_ms)));
    return static_cast<double>(ref_ms + diff) / 1000.0;
}

bool frame_time_ok(uint32_t ms, double ref_time) {
    if (!(ref_time == ref_time) || ref_time > 1e12 || ref_time < -1e12) return false;
    return std::fabs(frame_time(ms, ref_time) - ref_time) < 3600.0;
}

StateMsg state_from_frame(const JetFrame& f, uint32_t seq32, double ref_time) {
    StateMsg s{};
    s.client_id = f.peer;
    s.seq = seq32;
    s.game_time = frame_time(f.ms, ref_time);
    for (int i = 0; i < 3; ++i) {
        s.pos[i] = f.pos[i] / 256.0;
        s.vel[i] = f.vel[i] / 32.0f;
        s.ang[i] = angle_of(f.att[i]);
        s.rates[i] = f.rates[i] / 1000.0f;
    }
    return s;
}

JetAnimMsg anim_from_frame(const JetFrame& f) {
    JetAnimMsg a{};
    a.peer = f.peer;
    a.seq = f.seq;
    std::memcpy(a.axis, f.axis, sizeof(a.axis));
    a.throttle = f.throttle;
    a.engines = f.engines;
    a.engine_count = static_cast<uint8_t>((f.flags >> kFrameCountShift) & 0xf);
    a.flags = f.flags & (kAnimGun1 | kAnimGun2 | kAnimLook);
    a.config = f.config;
    a.look_yaw = f.look_yaw;
    a.look_pitch = f.look_pitch;
    return a;
}

}  // namespace LazyWorks::SF2Patch::net
