// What the game works out from its 4:3 screen and widescreen changes: see common/widescreen.h
#include <cmath>
#include <cstring>

#include "common/controls.h"
#include "common/meter.h"
#include "common/saves.h"
#include "common/widescreen.h"
#include "game/cheats.h"
#include "xdk/hle.h"

namespace {

using kernel::R32;
using kernel::W32;

float ReadFloat(uint32_t va) {
    float f;
    uint32_t v = R32(va);
    std::memcpy(&f, &v, 4);
    return f;
}

void WriteFloat(uint32_t va, float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    W32(va, v);
}

// an aligned pointer into the title's heap or image
bool Pointer(uint32_t p) { return p >= 0x00010000u && p < 0x08000000u && !(p & 3); }

constexpr uint32_t kSwapCount = SYM(D3D_Device) + 0x2AC4;  // CDevice_SwapCount in the 4361 layout

// a frame of the game's or a movie's was shown
void EndFrame() {
    widescreen::EndFrame();
    controls::Frame();
    meter::Step();
    saves::Step();
}

}  // namespace

// The two functions that call D3DDevice_Swap: the engine's end of frame and Bink's
X86_EXTERN_FUNC(__imp__sub_00020638);
X86_FUNC(sub_00020638) {
    uint32_t swaps = R32(kSwapCount);
    __imp__sub_00020638(ctx, base);
    if (R32(kSwapCount) == swaps) return;
    EndFrame();
    cheats::Step(ctx);
}

// The engine's last call before that Swap (ret 4): what it draws is over the picture
X86_EXTERN_FUNC(__imp__sub_0002045D);
X86_FUNC(sub_0002045D) {
    __imp__sub_0002045D(ctx, base);
    widescreen::EndScene();
}

X86_EXTERN_FUNC(__imp__sub_00189577);
X86_FUNC(sub_00189577) {
    uint32_t swaps = R32(kSwapCount);
    __imp__sub_00189577(ctx, base);
    if (R32(kSwapCount) != swaps) EndFrame();
}

// The view frustum from a perspective camera (thiscall, the frustum in ecx, the camera on the stack). The side planes
// come from the camera's horizontal field of view (+0x90, radians), the top and bottom from its height over width
// (+0x94). The camera is lent the wide view for the call, its vertical view the same, so culling covers what is shown.
X86_EXTERN_FUNC(__imp__sub_000169BF);
X86_FUNC(sub_000169BF) {
    float k = widescreen::Squeeze();
    uint32_t cam = R32(ctx.esp + 4);
    float fov = cam ? ReadFloat(cam + 0x90) : 0;
    if (k >= 1 || !(fov > 0 && fov < 3.1f)) {
        __imp__sub_000169BF(ctx, base);
        return;
    }
    float height = ReadFloat(cam + 0x94);
    WriteFloat(cam + 0x90, 2 * std::atan(std::tan(fov / 2) / k));
    WriteFloat(cam + 0x94, height * k);
    __imp__sub_000169BF(ctx, base);
    WriteFloat(cam + 0x90, fov);
    WriteFloat(cam + 0x94, height);
}

// A scene node's SetPosition (thiscall, a pointer to x, y, z on the stack)
X86_EXTERN_FUNC(__imp__sub_0002EB47);
X86_FUNC(sub_0002EB47) {
    uint32_t v = R32(ctx.esp + 4);
    if (ctx.ecx && v >= 0x00010000u) {
        widescreen::NodePlaced(ctx.ecx, ReadFloat(v), ReadFloat(v + 4), ReadFloat(v + 8));
    }
    __imp__sub_0002EB47(ctx, base);
}

// A target's marker (0x0012204E; the camera in edi) draws its bracket at the target's place on the screen, then calls
// this with 0 (with 1 for a target behind the camera) and tests that place, plus and minus the bracket's radius,
// against the screen; outside, or behind, the marker's arrow is put on the 4:3 screen's border, on the way from the
// middle to the target. In the wide picture a target past the 4:3 screen's side is still in view, so its x
// (the caller's [ebp+0x38], ebp being esp + 0x84 at both calls) is squeezed toward the middle first, as the HUD is.
// Nothing after the tests reads it.
X86_EXTERN_FUNC(__imp__sub_00121A12);
X86_FUNC(sub_00121A12) {
    uint32_t ret = R32(ctx.esp), arg = R32(ctx.esp + 4), marker = ctx.ecx;
    bool behind = ret == 0x00122227u && arg == 1;
    float k = widescreen::Squeeze();
    if (marker && (behind || (ret == 0x00122395u && arg == 0))) {
        widescreen::MarkerSeen(marker);
        uint32_t frame = ctx.esp + 0x84, cam = ctx.edi;
        int32_t w = int32_t(R32(cam + 8)), h = int32_t(R32(cam + 12));
        float x = ReadFloat(frame + 0x38), y = ReadFloat(frame + 0x3C);
        if (w >= 320 && w <= 4096 && h >= 240 && h <= 4096 && std::abs(x) < 1e6f && std::abs(y) < 1e6f) {
            float middle = float(w) / 2;
            x = middle + (x - middle) * k;
            WriteFloat(frame + 0x38, x);
            // the radius as the test takes it, at 0x0012239B
            uint32_t bracket = R32(marker + 0x84);
            float r = Pointer(bracket) ? ReadFloat(bracket + 0x28) * ReadFloat(0x0028CBD8) : 0;
            if (!std::isfinite(r)) r = 0;
            uint32_t arrow = R32(marker + 0x80);
            bool outside = behind || x - r < 0 || x + r > float(w) || y - r < 0 || y + r > float(h);
            if (k < 1 && outside && Pointer(arrow)) widescreen::ArrowSeen(arrow);
        }
    }
    __imp__sub_00121A12(ctx, base);
}
