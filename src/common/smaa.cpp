#include "common/smaa.h"

#include <algorithm>
#include <string>
#include <string_view>

#include "core/log.h"
#include "smaa_hlsl.h"  // kSmaaHlsl, CMake's copy of third_party/smaa/SMAA.hlsl

// the two tables SMAA looks its weights up in
#include "../../third_party/smaa/AreaTex.h"
#include "../../third_party/smaa/SearchTex.h"

namespace {

constexpr const char* kPresets[] = {"LOW", "MEDIUM", "HIGH", "ULTRA"};

// SMAA.hlsl leaves the language to these: a pass has its textures at t0 to t2 and two samplers
constexpr const char* kLanguage = R"(
cbuffer B : register(b1) { float4 metrics; };
Texture2D img0 : register(t0);
Texture2D img1 : register(t1);
Texture2D img2 : register(t2);
SamplerState linear_s : register(s0);
SamplerState point_s : register(s1);
#define SMAA_RT_METRICS metrics
#define SMAA_CUSTOM_SL
#define SMAATexture2D(tex) Texture2D tex
#define SMAATexturePass2D(tex) tex
#define SMAASampleLevelZero(tex, coord) tex.SampleLevel(linear_s, coord, 0)
#define SMAASampleLevelZeroPoint(tex, coord) tex.SampleLevel(point_s, coord, 0)
#define SMAASampleLevelZeroOffset(tex, coord, offset) tex.SampleLevel(linear_s, coord, 0, offset)
#define SMAASample(tex, coord) tex.SampleLevel(linear_s, coord, 0)
#define SMAASamplePoint(tex, coord) tex.SampleLevel(point_s, coord, 0)
#define SMAASampleOffset(tex, coord, offset) tex.SampleLevel(linear_s, coord, 0, offset)
#define SMAA_FLATTEN [flatten]
#define SMAA_BRANCH [branch]
)";

constexpr const char* kPasses = R"(
struct Edge { float4 p : SV_Position; float2 uv : TEXCOORD0; float4 o[3] : TEXCOORD1; };
struct Weight { float4 p : SV_Position; float2 uv : TEXCOORD0; float2 px : TEXCOORD1; float4 o[3] : TEXCOORD2; };
struct Blend { float4 p : SV_Position; float2 uv : TEXCOORD0; float4 o : TEXCOORD1; };
float4 corner(uint id, out float2 uv) {
    uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
Edge vs_edge(uint id : SV_VertexID) {
    Edge v;
    v.p = corner(id, v.uv);
    SMAAEdgeDetectionVS(v.uv, v.o);
    return v;
}
float4 ps_edge(Edge v) : SV_Target { return float4(SMAAColorEdgeDetectionPS(v.uv, v.o, img0), 0, 0); }
Weight vs_weight(uint id : SV_VertexID) {
    Weight v;
    v.p = corner(id, v.uv);
    SMAABlendingWeightCalculationVS(v.uv, v.px, v.o);
    return v;
}
float4 ps_weight(Weight v) : SV_Target {
    return SMAABlendingWeightCalculationPS(v.uv, v.px, v.o, img0, img1, img2, float4(0, 0, 0, 0));
}
Blend vs_blend(uint id : SV_VertexID) {
    Blend v;
    v.p = corner(id, v.uv);
    SMAANeighborhoodBlendingVS(v.uv, v.o);
    return v;
}
float4 ps_blend(Blend v) : SV_Target { return SMAANeighborhoodBlendingPS(v.uv, v.o, img0, img1); }
)";

// SMAA.hlsl without its comments, which are most of it, as a pass's source is hashed each time it runs. A pixel
// without an edge is written as none: a discarded one would keep the frame before's.
std::string Library() {
    std::string_view from = kSmaaHlsl;
    std::string s;
    for (size_t i = 0; i < from.size();) {
        if (from.substr(i, 2) == "/*") {
            size_t end = from.find("*/", i + 2);
            i = end == from.npos ? from.size() : end + 2;
        } else if (from.substr(i, 2) == "//") {
            i = std::min(from.find('\n', i), from.size());
        } else {
            char c = from[i++];
            if (c == '\r') continue;
            if (c != '\n' || s.empty() || s.back() != '\n') s += c;
        }
    }
    constexpr std::string_view kDiscard = "discard;", kNone = "return float2(0.0, 0.0);";
    for (size_t i = 0; (i = s.find(kDiscard, i)) != s.npos; i += kNone.size()) s.replace(i, kDiscard.size(), kNone);
    return s;
}

const char* Source(uint32_t quality) {
    static std::string sources[std::size(kPresets)];
    std::string& s = sources[quality - 1];
    if (s.empty()) s = std::string("#define SMAA_PRESET_") + kPresets[quality - 1] + "\n" + kLanguage + Library() + kPasses;
    return s.c_str();
}

}  // namespace

void Smaa::Reset() {
    area_ = search_ = edges_ = weights_ = out_ = nullptr;
    failed_ = 0;
}

bool Smaa::MakePictures(gpu::RenderContext& ctx, const gpu::Picture& in) {
    if (!area_) area_ = ctx.MakePicture(AREATEX_WIDTH, AREATEX_HEIGHT, DXGI_FORMAT_R8G8_UNORM, areaTexBytes, AREATEX_PITCH);
    if (!search_) {
        search_ = ctx.MakePicture(SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, DXGI_FORMAT_R8_UNORM, searchTexBytes, SEARCHTEX_PITCH);
    }
    if (out_ && (out_->w != in.w || out_->h != in.h || out_->fmt != in.fmt)) {
        for (gpu::Picture** p : {&edges_, &weights_, &out_}) {
            if (*p) ctx.ReleasePicture(*p);
            *p = nullptr;
        }
    }
    if (!edges_) edges_ = ctx.MakePicture(in.w, in.h, DXGI_FORMAT_R8G8_UNORM);
    if (!weights_) weights_ = ctx.MakePicture(in.w, in.h, DXGI_FORMAT_R8G8B8A8_UNORM);
    if (!out_) out_ = ctx.MakePicture(in.w, in.h, in.fmt);
    return area_ && search_ && edges_ && weights_ && out_;
}

gpu::Picture* Smaa::Apply(gpu::RenderContext& ctx, gpu::Picture& in, uint32_t quality) {
    quality = std::clamp(quality, 1u, uint32_t(std::size(kPresets)));
    if (failed_ == quality) return nullptr;
    const char* hlsl = Source(quality);
    const float metrics[4] = {1.0f / float(in.w), 1.0f / float(in.h), float(in.w), float(in.h)};
    auto pass = [&](const char* vs, const char* ps, const gpu::Picture* a, const gpu::Picture* b, const gpu::Picture* c,
                    gpu::Picture& to) {
        return ctx.RunPass({.hlsl = hlsl, .vs = vs, .ps = ps, .in = {a, b, c}, .constants = metrics,
                            .bytes = sizeof(metrics)}, to);
    };
    if (MakePictures(ctx, in) && pass("vs_edge", "ps_edge", &in, nullptr, nullptr, *edges_) &&
        pass("vs_weight", "ps_weight", edges_, area_, search_, *weights_) &&
        pass("vs_blend", "ps_blend", &in, weights_, nullptr, *out_)) {
        return out_;
    }
    LOGE("smaa: %s failed at %ux%u, the frame is shown without it", kPresets[quality - 1], in.w, in.h);
    failed_ = quality;
    return nullptr;
}
