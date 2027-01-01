#include "gpu/display_clock.h"

#include <windows.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <thread>

#include "app/app.h"
#include "core/log.h"

namespace gpu {
namespace {

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using Seconds = std::chrono::duration<double>;

constexpr int kSamples = 32;            // of the display's times, for each correction
constexpr double kOffTime = 0.2;        // of the time between two: one this far off is not where it was expected
constexpr int kKnown = 4, kMostBad = 4;  // corrections that fit until it is known, and that don't until it is not
constexpr int kMostQuick = 8;           // waits in a row that were none
constexpr auto kUnused = std::chrono::seconds(5);
constexpr auto kLookAgain = std::chrono::seconds(1);  // for the window on another display, or another mode

std::mutex g_m;
DisplayTimes g_times;
std::atomic<Clock::rep> g_asked{0};
std::atomic<bool> g_running{false};

ComPtr<IDXGIOutput> OutputOf(HMONITOR monitor) {
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return nullptr;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, &adapter) == S_OK; a++) {
        ComPtr<IDXGIOutput> output;
        for (UINT o = 0; adapter->EnumOutputs(o, &output) == S_OK; o++) {
            DXGI_OUTPUT_DESC desc{};
            if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor) return output;
        }
    }
    return nullptr;
}

void Tell(const DisplayTimes& t) {
    std::lock_guard lock(g_m);
    if (t.known != g_times.known) {
        if (t.known) LOG_FIRST(16, "display: a picture every %.4f ms (%.3f a second)", t.apart.count() * 1e3, 1 / t.apart.count());
        else LOG_FIRST(16, "display: its times are not known");
    }
    g_times = t;
}

// The waits end at such a time or somewhat after, never before: the least late of a few tells where it is
void Measure() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    HMONITOR monitor = nullptr;
    ComPtr<IDXGIOutput> output;
    uint32_t rate = 0;
    Clock::time_point looked{}, at{}, first{};
    double apart = 0, least = 0;
    int n = 0, off = 0, good = 0, bad = 0, quick = 0;
    while (Clock::now().time_since_epoch() - Clock::duration(g_asked.load()) < kUnused) {
        if (auto now = Clock::now(); now - looked > kLookAgain) {
            looked = now;
            HMONITOR on = MonitorFromWindow(static_cast<HWND>(app::Window()), MONITOR_DEFAULTTOPRIMARY);
            uint32_t hz = app::RefreshRate();
            if (on != monitor || hz != rate || !output) {
                monitor = on;
                rate = hz;
                output = rate ? OutputOf(monitor) : nullptr;
                apart = 0;
                Tell({});
            }
        }
        // a display that is off, or a driver that does not know, ends the wait at once
        auto began = Clock::now();
        bool waited = output && SUCCEEDED(output->WaitForVBlank());
        quick = waited && Seconds(Clock::now() - began).count() < 0.1 / rate ? quick + 1 : 0;
        if (!waited || quick > kMostQuick) {
            quick = 0;
            output = nullptr;
            Tell({});
            std::this_thread::sleep_for(kLookAgain);
            continue;
        }
        auto now = Clock::now();
        if (apart == 0) {
            apart = 1.0 / rate;
            at = first = now;
            n = off = good = bad = 0;
            least = apart;
            continue;
        }
        double since = Seconds(now - at).count(), late = since - std::round(since / apart) * apart;
        least = std::min(least, late);
        off += std::abs(late) > apart * kOffTime;
        if (++n < kSamples) continue;
        // over the time since the last one: the phase in full, the rate by a part of what it was off by
        double over = Seconds(now - first).count();
        at += std::chrono::duration_cast<Clock::duration>(Seconds(std::round(since / apart) * apart + least));
        if (good) apart = std::clamp(apart + least / (over / apart) * 0.25, 0.98 / rate, 1.02 / rate);
        bool fine = off < kSamples / 4;
        bad = fine ? 0 : bad + 1;
        good += fine;
        // once known, a busy moment does not undo it
        bool lost = bad > (good >= kKnown ? kMostBad : 0);
        Tell({at, Seconds(apart), good >= kKnown && !lost});
        if (lost) apart = 0;
        first = now;
        least = apart;
        n = off = 0;
    }
    Tell({});
    g_running = false;
}

}  // namespace

DisplayTimes GetDisplayTimes() {
    g_asked = Clock::now().time_since_epoch().count();
    if (!g_running.exchange(true)) std::thread(Measure).detach();
    std::lock_guard lock(g_m);
    return g_times;
}

}  // namespace gpu
