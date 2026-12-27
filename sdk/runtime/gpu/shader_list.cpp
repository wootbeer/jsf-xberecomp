#include "gpu/shader_list.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#include <unordered_set>

#include "app/game_info.h"
#include "core/log.h"
#include "kernel/kernel.h"

namespace gpu {

namespace {

enum : uint32_t { kPretransformed = 1, kQuad = 2, kSprite = 4 };
constexpr uint32_t kWords = sizeof(DrawRecipe) / 4;
constexpr uint32_t kSpan = 0x10000;  // the title's programs lie within this of shaders_at
constexpr uint32_t kProgramType = 0x2078;
constexpr uint32_t kInstructionsMax = 136;
constexpr uint32_t kDefWords = sizeof(PixelShader::def) / 4;

static_assert(sizeof(DrawRecipe) % 4 == 0 && std::is_trivially_copyable_v<DrawRecipe>);

// D3DPIXELSHADERDEF's combiner words into the key, as SetPixelShader loads them
void TakeDefinition(const uint32_t* d, PixelKey& k) {
    k.count = d[53];
    uint32_t stages = std::min<uint32_t>(k.count & 0xFF, 8);
    for (uint32_t i = 0; i < stages; i++) {
        k.a_in[i] = d[i];
        k.a_out[i] = d[26 + i];
        k.rgb_in[i] = d[34 + i];
        k.rgb_out[i] = d[45 + i];
    }
    k.final_abcd = d[8];
    k.final_efg = d[9];
    k.compare_mode = d[42];
    k.dot_mapping = d[55];
    k.input_texture = d[56];
}

bool Parse(const char* line, DrawRecipe& r) {
    uint32_t words[kWords] = {};
    for (const char* p = line; *p;) {
        char* end;
        unsigned long i = std::strtoul(p, &end, 16);
        if (end == p || *end != ':' || i >= kWords) return false;
        p = end + 1;
        words[i] = uint32_t(std::strtoul(p, &end, 16));
        if (end == p) return false;
        for (p = end; *p == ' ';) p++;
    }
    std::memcpy(static_cast<void*>(&r), words, sizeof(words));
    return true;
}

// the program at a recipe's offset, empty when there is none
std::vector<uint32_t> ReadProgram(uint32_t offset) {
    uint32_t at = app::kGame.shaders_at() + offset;
    uint32_t header = kernel::R32(at);
    uint32_t n = header >> 16;
    std::vector<uint32_t> out;
    if ((header & 0xFFFF) != kProgramType || n > kInstructionsMax) return out;
    for (uint32_t i = 0; i < n * 4; i++) out.push_back(kernel::R32(at + 4 + i * 4));
    return out;
}

// where the title has these words, plus 1; 0 when it made them itself
uint32_t FindWords(const uint32_t* words, size_t n) {
    uint32_t first = app::kGame.shaders_at();
    for (uint32_t o = 0; o + n * 4 <= kSpan; o += 4)
        if (!std::memcmp(kernel::HostPtr(first + o), words, n * 4)) return o + 1;
    return 0;
}

FILE* RecordFile() {
    static FILE* f = [] {
        wchar_t path[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"XBE_SHADER_LIST", path, MAX_PATH);
        return n && n < MAX_PATH && app::kGame.shaders_at ? _wfopen(path, L"a") : nullptr;
    }();
    return f;
}

}  // namespace

std::string ListedDraw::VertexHlsl() const {
    DrawShaders sh;
    sh.prog = r.program != 0;
    sh.quad = r.flags & kQuad;
    sh.sprite = r.flags & kSprite;
    sh.fk = r.fk;
    std::string src = ReversedDepthHlsl(
        ConsoleVertexHlsl(program, {uint16_t(r.regs), r.decode, (r.flags & kPretransformed) != 0}, sh));
    return sh.quad ? QuadHlsl(std::move(src)) : src;
}

std::string ListedDraw::PixelHlsl() const { return gpu::PixelHlsl(r.pk); }

std::vector<ListedDraw> ListedDraws(float scale, uint32_t samples) {
    std::vector<ListedDraw> out;
    if (!app::kGame.shaders_at) return out;
    uint32_t lost = 0;
    for (const char* line : app::kGame.shader_list) {
        ListedDraw d;
        if (!Parse(line, d.r) || d.r.key.samples != 1 || d.r.program > kSpan || d.r.pixel > kSpan) {
            lost++;
            continue;
        }
        bool wide = false;
        for (const TexInfo& t : d.r.pk.tex) wide |= (t.flags & kTexWide) != 0;
        if (wide && scale <= kUpscaledMin) continue;
        if (d.r.program) {
            d.program = ReadProgram(d.r.program - 1);
            if (d.program.empty()) {
                lost++;
                continue;
            }
        }
        if (d.r.pixel) {
            uint32_t def[kDefWords];
            std::memcpy(def, kernel::HostPtr(app::kGame.shaders_at() + d.r.pixel - 1), sizeof(def));
            TakeDefinition(def, d.r.pk);
        }
        d.r.key.zslope *= scale;
        out.push_back(d);
        if (samples <= 1) continue;
        d.r.key.samples = samples;
        out.push_back(std::move(d));
    }
    if (lost) LOGE("shader list: %u lines are not of this version", lost);
    return out;
}

void RecordDraw(const State& s, const Assembled& a, const DrawShaders& sh, const PixelKey& pk, const PsoKey& k,
                float scale) {
    FILE* f = RecordFile();
    if (!f || sh.variant || pk.variant) return;
    static std::unordered_set<uint64_t> seen;
    if (!seen.insert(Hash(&k, sizeof(k))).second) return;
    DrawRecipe r;
    std::memset(static_cast<void*>(&r), 0, sizeof(r));
    r.regs = a.regs;
    r.decode = a.decode;
    r.flags = (a.pretransformed ? kPretransformed : 0) | (sh.quad ? kQuad : 0) | (sh.sprite ? kSprite : 0);
    r.pk = pk;
    r.key = k;
    r.key.vs = r.key.ps = 0;
    r.key.zslope /= scale;
    if (sh.prog) {
        r.program = FindWords(s.vs->program.data(), s.vs->program.size());
        if (r.program <= 4) return;
        r.program -= 4;  // its header
    } else {
        r.fk = sh.fk;
    }
    if (pk.programmable) {
        if (!s.ps) return;
        PixelKey set = pk;
        TakeDefinition(s.ps->def, set);
        r.pixel = FindWords(s.ps->def, kDefWords);
        if (!r.pixel || std::memcmp(&set, &pk, sizeof(pk))) return;
        PixelKey& p = r.pk;
        p.count = p.final_abcd = p.final_efg = p.dot_mapping = p.input_texture = p.compare_mode = 0;
        for (int i = 0; i < 8; i++) p.rgb_in[i] = p.rgb_out[i] = p.a_in[i] = p.a_out[i] = 0;
    }
    uint32_t words[kWords];
    std::memcpy(words, &r, sizeof(words));
    for (uint32_t i = 0; i < kWords; i++)
        if (words[i]) std::fprintf(f, "%X:%X ", i, words[i]);
    std::fprintf(f, "\n");
    std::fflush(f);
}

}  // namespace gpu
