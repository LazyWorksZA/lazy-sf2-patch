#pragma once
// Offsets into SingleMission.dll's mission object (the MSN, not the +0xc0 view the screens use) and its records, for the
// July 2013 build only (callers check the stamp). See lazy-sf2-recon: recon-notes §31, §36.4 and §40.7.
#include <windows.h>

#include <cstddef>

namespace LazyWorks::SF2Patch::msn {

constexpr DWORD kSmStamp = 0x51d220e5, kSmSize = 0xc1000;

// Mission fields.
constexpr size_t kOffType = 0x2b20, kOffFlight = 0x2b24, kOffMember = 0x2b28, kOffSide = 0x30, kOffNation = 0x2904;
// The flight list (head, count) and the second (naval) list head; list nodes: next at +0, record at +8.
constexpr size_t kOffFlightHead = 0x2c10, kOffFlightCount = 0x2c18, kOffNavalHead = 0x2c24;
constexpr size_t kNodeNext = 0x00, kNodeRec = 0x08;
constexpr int kMaxFlights = 4096, kMaxWaypoints = 512;

// The flight record: nation (short), side mask, time offset (float), member count, waypoints, member records.
constexpr size_t kFlightNation = 0x80, kFlightSide = 0x88, kFlightOffset = 0x90, kFlightMembers = 0xe8;
constexpr size_t kFlightWaypoints = 0xf4, kFlightWaypointArr = 0xf8, kWaypointBytes = 0x30, kWaypointTime = 0x24;
constexpr size_t kFlightMemberArr = 0x938, kMemberBytes = 0x2d0, kMemberType = 0x128;

// More flight / second-list record fields (the map's unit icons).
constexpr size_t kRecCount = 0x84, kRecX = 0x98, kRecY = 0xa0;
constexpr size_t kRecFirstCmd = 0xfc, kRecFirstX = 0x100, kRecFirstY = 0x108;
constexpr size_t kRecFlags = 0x77c, kRecF780 = 0x780, kRecType = 0x786, kRecTargetArea = 0x78c, kRecBase = 0x790, kRecF798 = 0x798;

// The base (intel) table: count, array pointer, 0x118-byte entries.
constexpr size_t kOffBaseCount = 0x34c0, kOffBaseArray = 0x34c4, kBaseEntryBytes = 0x118;
constexpr size_t kBaseFlags = 0x10, kBaseX = 0x98, kBaseY = 0xa0;
constexpr int kMaxBases = 4096;

// SingleMission.dll RVA of the side mask (FRIENDLY | ENEMY | NEUTRAL bits), plain data.
constexpr DWORD kRvaSideMask = 0xb5d08;

}  // namespace LazyWorks::SF2Patch::msn
