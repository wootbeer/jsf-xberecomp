// The field of view and the draw distance (F10)
#include <algorithm>
#include <cmath>
#include <cstring>

#include "common/options.h"
#include "common/widescreen.h"
#include "xdk/hle.h"

namespace {

using kernel::R32;
using kernel::W32;

float ReadFloat(uint32_t va) {
    float f;
    std::memcpy(&f, kernel::HostPtr(va), 4);
    return f;
}

void WriteFloat(uint32_t va, float f) { std::memcpy(kernel::HostPtr(va), &f, 4); }

// of a view (0x00033621, in ebx) this is the whole screen or half of it, not a picture inside the HUD
bool Large(uint32_t view) { return int32_t(R32(view + 0x1C)) >= 288 && int32_t(R32(view + 0x20)) >= 216; }

}  // namespace

// Sets up a camera to draw with (thiscall on it; where it is, how it is turned, the field of view across in radians,
// whether it has no perspective; ret 0x10). A view does so each frame from its camera in the world, the near and far
// planes (+0x88, +0x8C) before it. The passes the view is then drawn in set the same camera again, by the other calls
// here; the one left out is a reflection's, always 90 degrees.
X86_EXTERN_FUNC(__imp__sub_00027113);
X86_FUNC(sub_00027113) {
    static bool large = false;  // the view under way
    uint32_t caller = R32(ctx.esp);
    bool view = caller == 0x0003369Bu;
    if (view) large = Large(ctx.ebx);
    bool pass = caller == 0x00032985u || caller == 0x00032B7Au || caller == 0x00032BFDu;
    if (large && (view || pass) && !R32(ctx.esp + 16)) {
        float fov = ReadFloat(ctx.esp + 12), far_plane = ReadFloat(ctx.ecx + 0x8C);
        uint32_t percent = std::clamp(g_options.field_of_view, 80u, 150u), further = std::min(g_options.draw_distance, 3u);
        if (percent != 100 && widescreen::InPlay() && fov > 0 && fov < 3.1f) {
            WriteFloat(ctx.esp + 12, 2 * std::atan(std::tan(fov / 2) * float(percent) / 100));
        }
        if (view && further && far_plane > 0 && far_plane < 1e7f) {
            WriteFloat(ctx.ecx + 0x8C, far_plane * float(1u << further));
        }
    }
    __imp__sub_00027113(ctx, base);
}
