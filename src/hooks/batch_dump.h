#pragma once
#include <cstddef>
#include <cstdint>

namespace LazyWorks::SF2Patch::hooks {

/// <summary>
/// Developer compression check (LAZYSF2_PROBE_DIR set, otherwise one relaxed load): appends the payload of a PeerFrames
/// or WorldStates datagram, before encryption, to net-batches.bin in the probe folder as a u32 length and the bytes. Only
/// the first 2,000 of each type are kept. Other types are ignored. Safe from any thread.
/// </summary>
void batch_dump(const uint8_t* data, size_t len);

}  // namespace LazyWorks::SF2Patch::hooks
