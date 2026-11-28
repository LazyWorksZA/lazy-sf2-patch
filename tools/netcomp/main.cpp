// Compression check for the net batches: reads a net-batches.bin dump (u32 length, then the payload, repeated; written by
// the developer probe) and reports, per datagram type, the mean saving of zlib level 1 and raw deflate, each applied to
// every payload on its own. LZ4 is not in vcpkg for this repo, so it is not measured. Developer tool, not shipped.
#include <miniz.h>

#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <vector>

namespace {

struct Stat {
    unsigned n = 0;
    double raw = 0, zlib = 0, deflate = 0, saved_zlib = 0, saved_deflate = 0;
};

size_t zlib_size(const uint8_t* d, size_t n) {
    std::vector<uint8_t> out(mz_compressBound(static_cast<mz_ulong>(n)));
    mz_ulong cap = static_cast<mz_ulong>(out.size());
    return mz_compress2(out.data(), &cap, d, static_cast<mz_ulong>(n), 1) == MZ_OK ? cap : n;
}

size_t deflate_size(const uint8_t* d, size_t n) {
    size_t out = 0;
    // Level 1, raw: a negative window leaves out the zlib header and checksum.
    void* p = tdefl_compress_mem_to_heap(d, n, &out, static_cast<int>(tdefl_create_comp_flags_from_zip_params(1, -15, MZ_DEFAULT_STRATEGY)));
    if (!p) return n;
    mz_free(p);
    return out;
}

void add(Stat& s, size_t raw, size_t z, size_t df) {
    ++s.n;
    s.raw += static_cast<double>(raw);
    s.zlib += static_cast<double>(z);
    s.deflate += static_cast<double>(df);
    s.saved_zlib += 1.0 - static_cast<double>(z) / static_cast<double>(raw);
    s.saved_deflate += 1.0 - static_cast<double>(df) / static_cast<double>(raw);
}

void print(const char* name, const Stat& s) {
    if (!s.n) {
        std::printf("%-12s none\n", name);
        return;
    }
    std::printf("%-12s %u payloads, mean %.0f B: zlib level 1 saves %.1f %% (mean %.0f B), raw deflate saves %.1f %% (mean %.0f B)\n",
                name, s.n, s.raw / s.n, 100.0 * s.saved_zlib / s.n, s.zlib / s.n, 100.0 * s.saved_deflate / s.n, s.deflate / s.n);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: lazysf2-netcomp net-batches.bin\n");
        return 2;
    }
    FILE* f = nullptr;
    if (fopen_s(&f, argv[1], "rb") != 0 || !f) {
        std::fprintf(stderr, "cannot open %s\n", argv[1]);
        return 2;
    }
    Stat peer, world, other;
    std::vector<uint8_t> buf;
    uint32_t n = 0;
    while (std::fread(&n, sizeof(n), 1, f) == 1) {
        if (n < 4 || n > 65536) {
            std::fprintf(stderr, "bad record length %u: stopping\n", n);
            break;
        }
        buf.resize(n);
        if (std::fread(buf.data(), 1, n, f) != n) break;
        // The Header is magic u16, version u8, type u8: 44 = PeerFrames, 23 = WorldStates (world_proto.h).
        Stat& s = buf[3] == 44 ? peer : buf[3] == 23 ? world : other;
        add(s, n, zlib_size(buf.data(), n), deflate_size(buf.data(), n));
    }
    std::fclose(f);
    print("PeerFrames", peer);
    print("WorldStates", world);
    if (other.n) print("other", other);
    const double best = std::max({peer.n ? peer.saved_zlib / peer.n : 0.0, peer.n ? peer.saved_deflate / peer.n : 0.0,
                                  world.n ? world.saved_zlib / world.n : 0.0, world.n ? world.saved_deflate / world.n : 0.0});
    std::printf("%s\n", best >= 0.20 ? "a saving of 20 percent or more: compression may pay" : "under 20 percent: compression does not pay");
    return 0;
}
