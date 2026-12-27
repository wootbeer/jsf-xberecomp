// Hooks for default.xbe. A strong definition replaces the recompiled function at that address; the original is
// __imp__sub_XXXXXXXX. Widescreen's are in widescreen_hooks.cpp
#include <chrono>
#include <cstring>

#include "xdk/hle.h"

// The loading bar (thiscall, how much is loaded, 0 to 1, on the stack): sets it and draws a frame, at every hundredth
// of a load. Each frame waits for the display, up to 1.7 seconds a load the console spent reading the disc meanwhile.
// One too soon after the last is left out; the load ends with a call for 1, which always draws.
X86_EXTERN_FUNC(__imp__sub_00074E32);
X86_FUNC(sub_00074E32) {
    using Clock = std::chrono::steady_clock;
    constexpr auto kApart = std::chrono::milliseconds(50);
    static Clock::time_point last;  // the title loads on one thread
    uint32_t bits = kernel::R32(ctx.esp + 4);
    float loaded;
    std::memcpy(&loaded, &bits, 4);
    if (loaded < 1 && Clock::now() - last < kApart) {
        ctx.esp += 8;  // ret 4
        return;
    }
    __imp__sub_00074E32(ctx, base);
    last = Clock::now();
}
