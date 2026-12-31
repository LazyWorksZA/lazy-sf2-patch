#include "thread_list.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <thread>

#include "test_checks.h"

namespace {

std::uintptr_t start_address(HANDLE thread) {
    using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static const auto query = reinterpret_cast<Query>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
    constexpr int kWin32StartAddress = 9;
    std::uintptr_t start = 0;
    return query && query(thread, kWin32StartAddress, &start, sizeof(start), nullptr) >= 0 ? start : 0;
}

/// <summary>The DLL that was last unloaded from this address, from the list of the last 64 that ntdll keeps, as name+0xoffset; empty if none.</summary>
std::string unloaded_place(std::uintptr_t address) {
    struct Event {  // RTL_UNLOAD_EVENT_TRACE
        void* base;
        SIZE_T size;
        ULONG sequence, timestamp, checksum;
        WCHAR name[32];
        ULONG version[2];
    };
    using Trace = void(NTAPI*)(ULONG** element_size, ULONG** element_count, void** events);
    const auto trace = reinterpret_cast<Trace>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetUnloadEventTraceEx"));
    ULONG *size = nullptr, *count = nullptr;
    void* events = nullptr;
    if (trace) trace(&size, &count, &events);
    const char* first = events ? *static_cast<const char**>(events) : nullptr;
    if (!first || !size || !count) return {};
    const Event* found = nullptr;
    for (ULONG i = 0; i < *count; ++i) {
        const auto* e = reinterpret_cast<const Event*>(first + i * *size);
        const auto base = reinterpret_cast<std::uintptr_t>(e->base);
        if (base && address >= base && address - base < e->size && (!found || e->sequence > found->sequence)) found = e;
    }
    if (!found) return {};
    char text[64];
    std::snprintf(text, sizeof(text), "%.32ls+0x%X", found->name, static_cast<unsigned>(address - reinterpret_cast<std::uintptr_t>(found->base)));
    return text;
}

/// <summary>The memory at an address that is in no image: its kind, protection, place in the region and first bytes.</summary>
std::string memory_place(std::uintptr_t address) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(address), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return "free memory";
    char text[96];
    std::snprintf(text, sizeof(text), "%s memory 0x%08X+0x%X, protection 0x%lX, bytes",
                  mbi.Type == MEM_PRIVATE ? "private" : mbi.Type == MEM_MAPPED ? "mapped" : "image",
                  static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(mbi.AllocationBase)),
                  static_cast<unsigned>(address - reinterpret_cast<std::uintptr_t>(mbi.AllocationBase)), mbi.Protect);
    std::string out = text;
    unsigned char bytes[16];
    SIZE_T got = 0;
    ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address), bytes, sizeof(bytes), &got);
    for (SIZE_T i = 0; i < got; ++i) {
        std::snprintf(text, sizeof(text), " %02X", bytes[i]);
        out += text;
    }
    return out;
}

/// <summary>Addresses as a 32-bit process sees them.</summary>
struct Range {
    std::uintptr_t base = 0, size = 0;
    bool has(std::uintptr_t a) const { return a >= base && a - base < size; }
};

/// <summary>The 64-bit ntdll in this 32-bit process, from the 64-bit loader's list, where it comes after the program. Empty if it was not found.
/// The start address of a 64-bit thread is cut to its lower half here, so the base is too.</summary>
Range ntdll64() {
    static const Range range = [] {
        struct ProcessBasicInformation64 { std::uint64_t status, peb, affinity, priority, id, parent; };
        using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
        using Read = LONG(NTAPI*)(HANDLE, std::uint64_t address, void*, std::uint64_t size, std::uint64_t* got);
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const auto query = reinterpret_cast<Query>(GetProcAddress(ntdll, "NtWow64QueryInformationProcess64"));
        const auto read = reinterpret_cast<Read>(GetProcAddress(ntdll, "NtWow64ReadVirtualMemory64"));
        ProcessBasicInformation64 info{};
        struct Process {  // the read refuses the pseudo handle of GetCurrentProcess
            HANDLE h = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, GetCurrentProcessId());
            ~Process() { if (h) CloseHandle(h); }
        } process;
        if (!query || !read || query(process.h, 0, &info, sizeof(info), nullptr) < 0) return Range{};
        const auto value = [&](std::uint64_t address) {
            std::uint64_t v = 0;
            return address && read(process.h, address, &v, sizeof(v), nullptr) >= 0 ? v : 0;
        };
        const std::uint64_t loader = value(info.peb + 0x18), program = value(loader ? loader + 0x10 : 0), entry = value(program);
        const std::uint64_t base = value(entry ? entry + 0x30 : 0), size = value(entry ? entry + 0x40 : 0), name = value(entry ? entry + 0x60 : 0);
        wchar_t text[10] = {};
        if (!base || !name || read(process.h, name, text, 9 * sizeof(wchar_t), nullptr) < 0 || _wcsicmp(text, L"ntdll.dll") != 0) return Range{};
        return Range{static_cast<std::uintptr_t>(base), static_cast<std::uintptr_t>(size & 0xFFFFFFFF)};
    }();
    return range;
}

/// <summary>True for a start in the 64-bit ntdll, unless a 32-bit module is or was at that address.</summary>
bool in_ntdll64(std::uintptr_t address) {
    HMODULE m = nullptr;
    return ntdll64().has(address) && unloaded_place(address).empty() &&
           !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(address), &m);
}

/// <summary>module+0xoffset, or what is known of the address when no module is loaded there (any more).</summary>
std::string place_of(std::uintptr_t address) {
    char text[MAX_PATH + 32], path[MAX_PATH] = {};
    HMODULE m = nullptr;
    if (in_ntdll64(address)) {
        std::snprintf(text, sizeof(text), "64-bit ntdll.dll+0x%X", static_cast<unsigned>(address - ntdll64().base));
        return text;
    }
    if (address && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      reinterpret_cast<LPCSTR>(address), &m) && GetModuleFileNameA(m, path, MAX_PATH)) {
        const char* slash = std::strrchr(path, '\\');
        std::snprintf(text, sizeof(text), "%s+0x%X", slash ? slash + 1 : path, static_cast<unsigned>(address - reinterpret_cast<std::uintptr_t>(m)));
    } else {
        std::snprintf(text, sizeof(text), "0x%08X, ", static_cast<unsigned>(address));
        const std::string unloaded = unloaded_place(address);
        return text + (unloaded.empty() ? "no module, " + memory_place(address) : unloaded + " (unloaded)");
    }
    return text;
}

/// <summary>Where Windows starts the workers of its thread pool, asked from inside one of them. 0 if there was no answer: then no thread is taken for a worker.</summary>
std::uintptr_t pool_worker_start() {
    static const std::uintptr_t start = [] {
        std::uintptr_t found = 0;
        PTP_WORK work = CreateThreadpoolWork([](PTP_CALLBACK_INSTANCE, void* p, PTP_WORK) { *static_cast<std::uintptr_t*>(p) = start_address(GetCurrentThread()); },
                                             &found, nullptr);
        if (!work) return found;
        SubmitThreadpoolWork(work);
        WaitForThreadpoolWorkCallbacks(work, FALSE);
        CloseThreadpoolWork(work);
        return found;
    }();
    return start;
}

}  // namespace

std::vector<ThreadInfo> list_threads() {
    std::vector<ThreadInfo> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    THREADENTRY32 e{};
    e.dwSize = sizeof(e);
    for (BOOL ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e)) {
        if (e.th32OwnerProcessID != GetCurrentProcessId()) continue;
        ThreadInfo t;
        t.id = e.th32ThreadID;
        if (HANDLE h = OpenThread(THREAD_QUERY_INFORMATION, FALSE, t.id)) {
            FILETIME created{}, ended{}, kernel{}, user{};
            if (GetThreadTimes(h, &created, &ended, &kernel, &user))
                t.created = (std::uint64_t{created.dwHighDateTime} << 32) | created.dwLowDateTime;
            t.start = start_address(h);
            CloseHandle(h);
        }
        out.push_back(t);
    }
    CloseHandle(snap);
    return out;
}

std::vector<ThreadInfo> threads_left(const std::vector<ThreadInfo>& before, const std::vector<ThreadInfo>& now) {
    if (now.empty()) return {ThreadInfo{}};
    const std::uintptr_t pool = pool_worker_start();
    std::vector<ThreadInfo> left;
    for (const ThreadInfo& t : now) {
        const bool was_there = std::any_of(before.begin(), before.end(), [&](const ThreadInfo& b) { return b.id == t.id && b.created == t.created; });
        const bool pool_worker = (pool && t.start == pool) || in_ntdll64(t.start);
        if (!was_there && !pool_worker) left.push_back(t);
    }
    return left;
}

std::string describe_threads(const std::vector<ThreadInfo>& threads) {
    std::string text;
    for (const ThreadInfo& t : threads) {
        if (!text.empty()) text += "; ";
        text += t.id ? std::to_string(t.id) + " started at " + place_of(t.start) : "the threads could not be listed";
    }
    return text.empty() ? "none" : text;
}

ThreadWatch::ThreadWatch() {
    pool_worker_start();  // starts a worker itself: before the first list, so that it is not reported
    seen_ = list_threads();
}

std::vector<std::string> ThreadWatch::look(const std::vector<ThreadInfo>& now) {
    if (now.empty()) return {describe_threads(threads_left({}, now))};
    std::vector<std::string> lines;
    for (const ThreadInfo& t : now) {
        if (std::any_of(seen_.begin(), seen_.end(), [&](const ThreadInfo& s) { return s.id == t.id && s.created == t.created; })) continue;
        seen_.push_back(t);
        lines.push_back((threads_left({}, {t}).empty() ? "pool worker: " : "left behind: ") + describe_threads({t}));
    }
    return lines;
}

unsigned parse_watch_seconds(const char* text) {
    unsigned seconds = 0;
    const char* end = text + std::strlen(text);
    const auto [stop, error] = std::from_chars(text, end, seconds);
    return error == std::errc{} && stop == end && seconds <= 86400 ? seconds : 0;
}

int watch_threads(unsigned seconds) {
    ThreadWatch watch;
    const ULONGLONG end = GetTickCount64() + seconds * 1000ull;
    do {
        Sleep(500);
        for (const std::string& line : watch.look()) {
            SYSTEMTIME now;
            GetLocalTime(&now);
            std::printf("%02d:%02d:%02d %s\n", now.wHour, now.wMinute, now.wSecond, line.c_str());
        }
    } while (GetTickCount64() < end);
    std::printf("watched for %u s\n", seconds);
    return 0;
}

/// <summary>What threads_left counts and what it leaves out, with real threads of this program and of the Windows thread pool.</summary>
void thread_list_tests() {
    tprintf("thread list\n");
    HANDLE go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const auto before = list_threads();
    ThreadWatch watch;
    expect(!before.empty() && threads_left(before, before).empty(), "thread list: the threads of before are not left behind");
    {
        std::thread own([&] { WaitForSingleObject(go, INFINITE); });
        const auto left = threads_left(before);
        note("left: %s", describe_threads(left).c_str());
        expect(left.size() == 1 && left[0].id == GetThreadId(own.native_handle()), "thread list: a new thread of the program is left behind");
        expect(describe_threads(left).find("lazysf2-net-tests.exe+0x") != std::string::npos, "thread list: and its description names the module where it started");
        const auto left_behind = [&] {  // Windows can start a pool worker of its own at any moment: those lines do not count
            auto lines = watch.look();
            std::erase_if(lines, [](const std::string& l) { return l.find("left behind") == std::string::npos; });
            return lines;
        };
        const auto lines = left_behind();
        expect(lines.size() == 1 && lines[0].find("lazysf2-net-tests.exe+0x") != std::string::npos,
               "thread watch: a new thread of the program is reported as left behind, with its start");
        expect(left_behind().empty(), "thread watch: and only once");
        SetEvent(go);
        own.join();
    }
    {  // several at once, so that the pool needs new threads
        ResetEvent(go);
        struct Shared { HANDLE go; volatile LONG running = 0; } shared{go};
        PTP_WORK work = CreateThreadpoolWork([](PTP_CALLBACK_INSTANCE, void* p, PTP_WORK) {
            auto* s = static_cast<Shared*>(p);
            InterlockedIncrement(&s->running);
            WaitForSingleObject(s->go, INFINITE);
        }, &shared, nullptr);
        const auto earlier = list_threads();
        for (int i = 0; i < 8; ++i) SubmitThreadpoolWork(work);
        for (int i = 0; i < 3000 && shared.running < 8; ++i) Sleep(10);
        const auto now = list_threads();
        const auto left = threads_left(earlier, now);
        note("left: %s", describe_threads(left).c_str());
        expect(shared.running == 8 && now.size() > earlier.size() && left.empty(), "thread list: new workers of the Windows thread pool are not");
        const auto lines = watch.look();
        expect(!lines.empty() && std::all_of(lines.begin(), lines.end(), [](const std::string& l) { return l.find("pool worker") != std::string::npos; }),
               "thread watch: the workers of the Windows thread pool are reported as such");
        SetEvent(go);
        WaitForThreadpoolWorkCallbacks(work, FALSE);
        CloseThreadpoolWork(work);
    }
    CloseHandle(go);
    {  // code that is in no image, as another program puts it into a process
        constexpr std::uintptr_t kHalf = 0x400000;  // larger than the 64-bit ntdll: one of the halves is outside it
        void* code = VirtualAlloc(nullptr, 2 * kHalf, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        const auto base = reinterpret_cast<std::uintptr_t>(code);
        const std::uintptr_t offset = ntdll64().has(base + 0x10) ? kHalf + 0x10 : 0x10;
        const std::string text = describe_threads({{102, 8, base + offset}});
        note("%s", text.c_str());
        expect(text.find("private memory") != std::string::npos && text.find(offset == 0x10 ? "+0x10," : "+0x400010,") != std::string::npos,
               "thread list: a start in memory of no module is described by that memory");
        VirtualFree(code, 0, MEM_RELEASE);
    }
    {
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dll = exe;
        dll = dll.substr(0, dll.find_last_of(L'\\') + 1) + L"LazySF2NetLifeTest.dll";
        HMODULE m = LoadLibraryW(dll.c_str());
        const auto start = m ? reinterpret_cast<std::uintptr_t>(GetProcAddress(m, "life_hits")) : 0;
        if (m) FreeLibrary(m);
        const std::string text = describe_threads({{103, 9, start}});
        note("%s", text.c_str());
        expect(start && text.find("LazySF2NetLifeTest.dll+0x") != std::string::npos && text.find("unloaded") != std::string::npos,
               "thread list: a start in a DLL that is unloaded names that DLL");
    }
    {  // the size is checked against the file, which a 32-bit process reaches as Sysnative
        const Range range = ntdll64();
        wchar_t windows[MAX_PATH] = {};
        GetWindowsDirectoryW(windows, MAX_PATH);
        unsigned char head[4096] = {};
        DWORD got = 0;
        HANDLE f = CreateFileW((std::wstring(windows) + L"\\Sysnative\\ntdll.dll").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            ReadFile(f, head, sizeof(head), &got, nullptr);
            CloseHandle(f);
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(head + reinterpret_cast<const IMAGE_DOS_HEADER*>(head)->e_lfanew);
        expect(got == sizeof(head) && range.size && range.size == nt->OptionalHeader.SizeOfImage, "thread list: the 64-bit ntdll of this process is found");
        std::uintptr_t at = 0x1000;  // the first page that no 32-bit module covers: where Windows puts the two changes with each boot
        while (at < range.size && !in_ntdll64(range.base + at)) at += 0x1000;
        const ThreadInfo worker{104, 10, range.base + at}, after{105, 11, range.base + range.size};
        note("%s; %s", describe_threads({worker}).c_str(), describe_threads({after}).c_str());
        if (range.size && at >= range.size) tprintf("  (32-bit modules cover all of the 64-bit ntdll: its workers were not tested)\n");
        else expect(range.size && threads_left({}, {worker}).empty() && describe_threads({worker}).find("64-bit ntdll.dll+0x") != std::string::npos,
               "thread list: a thread that started in the 64-bit ntdll is not left behind, it is a worker of Windows' other pool");
        expect(range.size && threads_left({}, {after}).size() == 1, "thread list: one that started just after it is");
    }
    const auto unlisted = watch.look({});
    expect(unlisted.size() == 1 && unlisted[0].find("could not be listed") != std::string::npos, "thread watch: a look that could not list the threads says so");
    expect(parse_watch_seconds("1") == 1 && parse_watch_seconds("86400") == 86400, "thread watch: takes 1 second to a day");
    expect(!parse_watch_seconds("abc") && !parse_watch_seconds("5m") && !parse_watch_seconds("-1") && !parse_watch_seconds("0") && !parse_watch_seconds("") &&
               !parse_watch_seconds("86401") && !parse_watch_seconds("99999999999"),
           "thread watch: refuses other times");
    const ThreadInfo old{100, 5, 0x1000};
    expect(threads_left({old}, {{100, 6, 0x1000}}).size() == 1, "thread list: a new thread with the id of an old one is left behind");
    expect(threads_left({old}, {old, {101, 7, 0}}).size() == 1, "thread list: so is a thread whose start is not known");
    const auto unread = threads_left({old}, {});
    expect(unread.size() == 1 && describe_threads(unread).find("could not be listed") != std::string::npos,
           "thread list: without a list of the threads now, something may be left behind, and the description says so");
}
