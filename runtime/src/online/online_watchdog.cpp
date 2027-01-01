// Online play: a hang watchdog for testing. OnlineGame::OnFrame ticks it every game frame (on the
// thread the guest runs on); when no frame comes for 5 s, that thread is stopped for a moment and its
// native stack is unwound and logged ("online: HANG ..."), three times a second apart (the same place
// every time: a loop), as exe+offset addresses for llvm-symbolizer (image base 0x140000000).
#ifdef _WIN32
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

#include "runtime_log.h"

namespace OnlineWatchdog {
namespace {

std::atomic<uint64_t> g_tick{0};
std::atomic<bool> g_started{false};
HANDLE g_thread = nullptr;

constexpr int kMaxFrames = 48;

int Walk(DWORD64* out) {
    if (SuspendThread(g_thread) == static_cast<DWORD>(-1)) return 0;
    CONTEXT c{};
    c.ContextFlags = CONTEXT_FULL;
    int n = 0;
    if (GetThreadContext(g_thread, &c)) {
        for (; n < kMaxFrames && c.Rip != 0; ++n) {
            out[n] = c.Rip;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
            if (fe == nullptr) {   // a leaf: its return address is on top of the stack
                c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
                c.Rsp += 8;
            } else {
                void* handler = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fe, &c, &handler, &frame, nullptr);
            }
        }
    }
    ResumeThread(g_thread);   // before logging: the stopped thread may hold the log's lock
    return n;
}

std::string Where(DWORD64 a) {
    HMODULE mod = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(a), &mod) && mod != nullptr) {
        GetModuleFileNameA(mod, name, sizeof name);
    }
    const char* base = name;
    for (const char* p = name; *p != 0; ++p) if (*p == '\\' || *p == '/') base = p + 1;
    char buf[MAX_PATH + 64];
    std::snprintf(buf, sizeof buf, "%s+0x%llx", base,
                  static_cast<unsigned long long>(a - reinterpret_cast<DWORD64>(mod)));
    return buf;
}

void Watch() {
    RT_LOGF(RT_TAG_RUNTIME, "online: hang watchdog on\n");
    uint64_t last = g_tick.load();
    auto since = std::chrono::steady_clock::now();
    int samples = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const uint64_t now = g_tick.load();
        if (now != last) {
            if (samples > 0) RT_LOGF(RT_TAG_RUNTIME, "online: HANG over: frames again (after %llu)\n",
                                     static_cast<unsigned long long>(last));
            last = now;
            since = std::chrono::steady_clock::now();
            samples = 0;
            continue;
        }
        const double stuck = std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
        if (samples >= 3 || stuck < 5.0 + samples) continue;
        DWORD64 frames[kMaxFrames];
        const int n = Walk(frames);
        ++samples;
        std::string text;
        for (int i = 0; i < n; ++i) text += " " + Where(frames[i]);
        RT_LOGF(RT_TAG_RUNTIME, "online: HANG sample %d: no frame for %.1f s (frame %llu); stack:%s\n", samples, stuck,
                static_cast<unsigned long long>(now), text.c_str());
    }
}

} // namespace

void Tick() {
    if (!g_started.exchange(true)) {
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_thread, THREAD_ALL_ACCESS,
                        FALSE, 0);
        std::thread(Watch).detach();
    }
    g_tick.fetch_add(1, std::memory_order_relaxed);
}

} // namespace OnlineWatchdog
#else
namespace OnlineWatchdog {
void Tick() {}
}
#endif
