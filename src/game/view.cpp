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

bool g_large = false;  // the view under way is a Large one

// of a view (0x00033621, in ebx) this is the whole screen or half of it, not a picture inside the HUD
bool Large(uint32_t view) { return int32_t(R32(view + 0x1C)) >= 288 && int32_t(R32(view + 0x20)) >= 216; }

}  // namespace

// Sets up a camera to draw with (thiscall on it; where it is, how it is turned, the field of view across in radians,
// whether it has no perspective; ret 0x10). A view does so each frame from its camera in the world, the near and far
// planes (+0x88, +0x8C) before it. The passes the view is then drawn in set the same camera again, by the other calls
// here; the one left out is a reflection's, always 90 degrees.
X86_EXTERN_FUNC(__imp__sub_00027113);
X86_FUNC(sub_00027113) {
    uint32_t caller = R32(ctx.esp);
    bool view = caller == 0x0003369Bu;
    if (view) g_large = Large(ctx.ebx);
    bool pass = caller == 0x00032985u || caller == 0x00032B7Au || caller == 0x00032BFDu;
    if (g_large && (view || pass) && !R32(ctx.esp + 16)) {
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

// Picks the model of a node with levels of detail (thiscall, the camera's distance; ret 4): +0xE0 to +0xE4 point to
// levels of a near, a far (0 without end) and a model. Past the last one's far there is none: whole squares of land come
// in that way, well inside the far plane. A longer draw distance brings the node nearer for this, but not to before its
// first level.
X86_EXTERN_FUNC(__imp__sub_0002F047);
X86_FUNC(sub_0002F047) {
    uint32_t further = std::min(g_options.draw_distance, 3u), level = R32(ctx.ecx + 0xE0);
    if (further && g_large && level && level < R32(ctx.ecx + 0xE4)) {
        float distance = ReadFloat(ctx.esp + 4), nearest = ReadFloat(R32(level));
        WriteFloat(ctx.esp + 4, std::max(distance / float(1u << further), std::min(distance, nearest)));
    }
    __imp__sub_0002F047(ctx, base);
}
