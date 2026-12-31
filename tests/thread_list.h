#pragma once
// The threads of this process and where each one started, for checks that nothing leaves a thread behind.

#include <cstdint>
#include <string>
#include <vector>

struct ThreadInfo {
    unsigned long id = 0;
    std::uint64_t created = 0;  // with the id, the thread's identity: Windows uses an id again
    std::uintptr_t start = 0;   // the start address, 0 if it could not be read
};

std::vector<ThreadInfo> list_threads();

/// <summary>The threads of now that are not in before, without the workers of the two Windows thread pools: loading a DLL starts some, and they stay for as long as Windows likes.
/// The second pool is in the 64-bit ntdll that every 32-bit process has; Windows can start a worker there at any time, in all programs at once.
/// Work of ours that hangs in the pool is therefore not seen; the mod uses no pool. If the threads could not be listed (now is empty), one thread with id 0 is left.</summary>
std::vector<ThreadInfo> threads_left(const std::vector<ThreadInfo>& before, const std::vector<ThreadInfo>& now = list_threads());

/// <summary>Each thread's id and the module+0xoffset where it started, for a note.</summary>
std::string describe_threads(const std::vector<ThreadInfo>& threads);

/// <summary>Reports the threads that appear in this process, one line for each: "left behind" when threads_left counts it, else "pool worker".</summary>
class ThreadWatch {
public:
    ThreadWatch();
    std::vector<std::string> look(const std::vector<ThreadInfo>& now = list_threads());  // the threads that are new since the last look

private:
    std::vector<ThreadInfo> seen_;
};

/// <summary>The control for a check that sees something foreign: this program runs nothing of ours for the given seconds and prints each new thread with the time.
/// It looks twice a second: a thread that lives shorter can be missed.</summary>
int watch_threads(unsigned seconds);

/// <summary>A whole number of seconds from 1 to a day, or 0.</summary>
unsigned parse_watch_seconds(const char* text);
