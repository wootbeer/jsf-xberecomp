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

// A sphere against a camera's view (thiscall, the frustum in ecx, at +0x10 in the camera; the sphere on the stack: x, y,
// z, -, radius), as called for a scene node about to be drawn. The HUD's camera is orthographic (+0x98) and looks at the
// 4:3 screen's pixels, so the bracket of a target past its sides, still in the wide picture, was left out: such a node
// is tested where the wide picture has it. Other pieces keep the game's test: past the side is where it hides them.
X86_EXTERN_FUNC(__imp__sub_00016B3F);
X86_FUNC(sub_00016B3F) {
    uint32_t cam = ctx.ecx - 0x10, sphere = R32(ctx.esp + 4);
    float k = 1;
    if (R32(ctx.esp) == 0x0002F623u && R32(cam + 0x98)) k = widescreen::Squeeze();
    if (k < 1) {
        float x = ReadFloat(sphere), y = ReadFloat(sphere + 4), r = ReadFloat(sphere + 0x10), w = float(int32_t(R32(cam + 8)));
        if ((x + r <= 0 || x - r >= w) && widescreen::NearBracket(x, y, r)) {
            WriteFloat(sphere, w / 2 + (x - w / 2) * k);
            __imp__sub_00016B3F(ctx, base);
            WriteFloat(sphere, x);
            return;
        }
    }
    __imp__sub_00016B3F(ctx, base);
}

// A target's marker (0x0012204E; the marker in esi, the camera in edi) puts its bracket at the target's place on the
// screen and tests that place, plus and minus the bracket's radius, against the screen; outside, or for a target behind
// the camera, the marker's arrow is put on the 4:3 screen's border, on the way from the middle to the target. In the
// wide picture a target past the 4:3 screen's side is still in view, so its x (the marker function's [ebp+0x38], ebp
// being esp + 0x84 at the calls below) is squeezed toward the middle before the tests, as the HUD is. Nothing after
// them reads it.
static void SqueezeTarget(X86Context& ctx) {
    float k = widescreen::Squeeze();
    uint32_t at = ctx.esp + 0x84 + 0x38;
    int32_t w = int32_t(R32(ctx.edi + 8));
    float x = ReadFloat(at);
    if (k < 1 && w >= 320 && w <= 4096 && std::abs(x) < 1e6f) WriteFloat(at, float(w) / 2 + (x - float(w) / 2) * k);
}

// shows or hides a marker's bracket (thiscall, 1 to hide): called before the tests when it has one
X86_EXTERN_FUNC(__imp__sub_00121A12);
X86_FUNC(sub_00121A12) {
    uint32_t ret = R32(ctx.esp);
    if (ret == 0x00122227u || ret == 0x00122395u) {
        widescreen::MarkerSeen(ctx.ecx);
        SqueezeTarget(ctx);
    }
    __imp__sub_00121A12(ctx, base);
}

// whether a point is on the screen (thiscall on the camera): for a marker with no bracket the only test
X86_EXTERN_FUNC(__imp__sub_0002726F);
X86_FUNC(sub_0002726F) {
    if (R32(ctx.esp) == 0x00122412u && !R32(ctx.esi + 0x84)) SqueezeTarget(ctx);
    __imp__sub_0002726F(ctx, base);
}

// shows or hides a marker's arrow (thiscall, 1 to hide): called from 0x00122432 when the arrow is shown and placed
X86_EXTERN_FUNC(__imp__sub_001219BD);
X86_FUNC(sub_001219BD) {
    uint32_t ret = R32(ctx.esp), marker = ctx.ecx;
    if (ret == 0x00122437u) {
        if (!R32(marker + 0x84)) {
            widescreen::MarkerSeen(marker);
            bool behind = R32(ctx.esp + 0x84 + 0x64) >> 16 & 0xFF;  // [ebp+0x66]: neither call above was made
            if (behind) SqueezeTarget(ctx);
        }
        uint32_t arrow = R32(marker + 0x80);
        if (widescreen::Squeeze() < 1 && Pointer(arrow)) widescreen::ArrowSeen(arrow);
    }
    __imp__sub_001219BD(ctx, base);
}
