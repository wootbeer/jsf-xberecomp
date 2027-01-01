// The engine's text at more than the console's resolution
#include <bit>
#include <cstdint>

#include "kernel/kernel.h"
#include "xdk/hle.h"

// The text builder (0x00012C3B; its ebp, and the letter in esi) makes a quad for each letter, from 0 to the font's height
// and from +0x18 to +0x1C in its texture, where the next row of letters begins. The console's pixels stop half a texel
// short of that row, but at a higher resolution the filter reached it, and the accents of its capitals were drawn as
// lines under the text. Each quad ends half a texel higher, and its place in the texture with it. Just under half, so
// that at the console's own resolution the same pixels are drawn. The bottom row of a letter's cell is empty.
namespace {

using kernel::R32;
using kernel::W32;

constexpr float kTrim = 0.49f;

float ReadFloat(uint32_t va) { return std::bit_cast<float>(R32(va)); }

// the font's height, with [ebp+0xC] the text's font
float Height(uint32_t ebp) { return float(R32(R32(R32(ebp + 0xC) + 0x14) + 0x20)); }

// (corner, u, v, channel), thiscall: for the two corners at a letter's bottom
void TrimTexture(X86Context& ctx) {
    uint32_t ret = R32(ctx.esp);
    if (ret != 0x00013063u && ret != 0x00013116u) return;
    float height = Height(ctx.ebp);
    if (!(height > 2)) return;
    float top = ReadFloat(ctx.esi + 0x18), bottom = ReadFloat(ctx.esi + 0x1C);
    W32(ctx.esp + 0xC, std::bit_cast<uint32_t>(bottom - (bottom - top) * kTrim / height));
}

}  // namespace

// a mesh's count of vertices: asked for each letter once its height is at [ebp-0x14], where both bottom corners have it
X86_EXTERN_FUNC(__imp__sub_0001514C);
X86_FUNC(sub_0001514C) {
    if (R32(ctx.esp) == 0x00012FDBu) {
        float height = Height(ctx.ebp);
        if (height > 2) W32(ctx.ebp - 0x14, std::bit_cast<uint32_t>(height - kTrim));
    }
    __imp__sub_0001514C(ctx, base);
}

// a vertex's place in the texture, for each of the two kinds of mesh
X86_EXTERN_FUNC(__imp__sub_0001548D);
X86_FUNC(sub_0001548D) {
    TrimTexture(ctx);
    __imp__sub_0001548D(ctx, base);
}
X86_EXTERN_FUNC(__imp__sub_000196BD);
X86_FUNC(sub_000196BD) {
    TrimTexture(ctx);
    __imp__sub_000196BD(ctx, base);
}
