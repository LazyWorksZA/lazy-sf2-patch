#pragma once
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace LazyWorks::SF2Patch::net {

/// <summary>The developer compression dump: net-batches.bin in a folder, one u32 length and the bytes per payload.</summary>
class BatchDumpFile {
public:
    ~BatchDumpFile() { close(); }
    bool open(const std::wstring& dir) {
        close();
        return _wfopen_s(&f_, (dir + L"\\net-batches.bin").c_str(), L"wb") == 0 && f_;
    }
    bool is_open() const { return f_ != nullptr; }
    void add(const uint8_t* d, size_t n) {
        if (!f_) return;
        const uint32_t len = static_cast<uint32_t>(n);
        std::fwrite(&len, sizeof(len), 1, f_);
        std::fwrite(d, 1, n, f_);
        if (++count_ % 100 == 0) std::fflush(f_);
    }
    void close() {
        if (f_) std::fclose(f_);
        f_ = nullptr;
    }

private:
    FILE* f_ = nullptr;
    unsigned count_ = 0;
};

}  // namespace LazyWorks::SF2Patch::net
