// The menus' text at more than the console's resolution
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "kernel/kernel.h"
#include "xdk/hle.h"

namespace {

using kernel::R32;

struct Vertex {
    float x, y, z, rhw;
    uint32_t colour;
    float u, v;
};
static_assert(sizeof(Vertex) == 0x1C);
using Letter = std::array<Vertex, 4>;

// Takes the outer half texel off both ends of one axis. Just under half, so that at the console's own resolution the
// same pixels are drawn
void Trim(Letter& l, float Vertex::*at, float Vertex::*tex, float texels) {
    auto [lo, hi] = std::minmax_element(l.begin(), l.end(), [&](const Vertex& a, const Vertex& b) { return a.*at < b.*at; });
    float a0 = *lo.*at, a1 = *hi.*at, t0 = *lo.*tex, t1 = *hi.*tex;
    float across = std::abs(t1 - t0) * texels;
    if (!(across > 2) || !(a1 > a0)) return;
    float part = 0.49f / across;
    for (Vertex& v : l) {
        float p = (v.*at - a0) / (a1 - a0);
        p = p < 0.5f ? part : 1 - part;
        v.*at = a0 + (a1 - a0) * p;
        v.*tex = t0 + (t1 - t0) * p;
    }
}

}  // namespace

// The XDK font class's draw (thiscall): +0x38 letters of four vertices each, the last ending at +0x34, from a texture of
// +0x04 by +0x08. A letter is drawn to the edge of its place in the texture; the console's pixels stop half a texel
// short of it, but at a higher resolution the filter reached the letters below and drew lines of them under the text.
X86_EXTERN_FUNC(__imp__sub_001D1800);
X86_FUNC(sub_001D1800) {
    static std::vector<Letter> trimmed;  // the class may draw the same letters twice
    uint32_t font = ctx.ecx, count = R32(font + 0x38), end = R32(font + 0x34);
    float w = float(R32(font + 4)), h = float(R32(font + 8));
    if (count && count <= 0x1000 && end > count * sizeof(Letter)) {
        auto* at = static_cast<uint8_t*>(kernel::HostPtr(end - count * uint32_t(sizeof(Letter))));
        trimmed.resize(std::max(trimmed.size(), size_t(count)));
        for (uint32_t i = 0; i < count; i++, at += sizeof(Letter)) {
            if (!std::memcmp(at, &trimmed[i], sizeof(Letter))) continue;
            Letter l;
            std::memcpy(&l, at, sizeof(l));
            Trim(l, &Vertex::x, &Vertex::u, w);
            Trim(l, &Vertex::y, &Vertex::v, h);
            std::memcpy(at, &l, sizeof(l));
            trimmed[i] = l;
        }
    }
    __imp__sub_001D1800(ctx, base);
}
