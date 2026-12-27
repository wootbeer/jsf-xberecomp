// The draws a title is known to make, as settings alone, listed in app::GameInfo::shader_list: their shaders are built
// from the player's own copy of the title at the first start, before it asks for them.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "gpu/backend_common.h"
#include "gpu/shaders.h"
#include "gpu/state.h"
#include "gpu/vertex.h"

namespace gpu {

// what a draw's shaders and pipeline are made from. A line of the list holds its words but the zeros, hexadecimal
// index:value pairs; the title's own programs and combiner words are not in it, only where the title has them
struct DrawRecipe {
    uint32_t program = 0;  // the vertex program's offset past app::GameInfo::shaders_at plus 1, 0 the fixed function
    uint32_t pixel = 0;    // the pixel shader definition's, the same way
    uint32_t regs = 0;
    uint32_t flags = 0;    // kPretransformed, kQuad, kSprite
    uint64_t decode = 0;
    FixedKey fk;
    PixelKey pk;
    PsoKey key;  // without its shaders; zslope for a target of the console's size
};

struct ListedDraw {
    DrawRecipe r;
    std::vector<uint32_t> program;
    std::string VertexHlsl() const;
    std::string PixelHlsl() const;
};

// the list for targets scale times the console's size and of this many samples; the title is in memory
std::vector<ListedDraw> ListedDraws(float scale, uint32_t samples);

// with XBE_SHADER_LIST=file in the environment each new draw is added to the file as a line, for tools to sort
void RecordDraw(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk, const PsoKey& k,
                float scale);

}  // namespace gpu
