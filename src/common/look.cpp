#include "common/look.h"

#include <algorithm>

#include "common/options.h"
#include "common/widescreen.h"
#include "core/log.h"

namespace {

constexpr const char* kBloomHlsl = R"(
cbuffer B : register(b1) { float4 params; };  // xy a step in uv, z the threshold or the strength
Texture2D img : register(t0);
SamplerState linear_s : register(s0);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float3 tap(float2 uv) { return img.SampleLevel(linear_s, uv, 0).rgb; }
// the brightest of four taps, so a small light isn't averaged away, from the threshold up to full over 0.1
float4 ps_bright(O i) : SV_Target {
    float2 a = params.xy, b = float2(a.x, -a.y);
    float3 c = max(max(tap(i.uv - a), tap(i.uv + b)), max(tap(i.uv - b), tap(i.uv + a)));
    float k = saturate((max(c.r, max(c.g, c.b)) - params.z) / 0.1);
    return float4(c * k * k, 1);
}
float4 ps_blur(O i) : SV_Target {
    static const float kWeight[5] = {0.2270270270, 0.1945945946, 0.1216216216, 0.0540540541, 0.0162162162};
    float3 c = tap(i.uv) * kWeight[0];
    for (int n = 1; n < 5; n++) c += (tap(i.uv + params.xy * n) + tap(i.uv - params.xy * n)) * kWeight[n];
    return float4(c, 1);
}
float4 ps_add(O i) : SV_Target { return float4(tap(i.uv) * params.z, 0); }
)";

// FXAA's compact form: an edge from the brightness of the four diagonal neighbours, averaged along itself; the wider
// average unless that crossed the edge
constexpr const char* kFxaaHlsl = R"(
cbuffer B : register(b1) { float4 params; };  // xy a texel in uv
Texture2D img : register(t0);
SamplerState linear_s : register(s0);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float3 tap(float2 uv) { return img.SampleLevel(linear_s, uv, 0).rgb; }
float luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
float4 psmain(O i) : SV_Target {
    float2 px = params.xy, uv = i.uv;
    float3 middle = tap(uv);
    float m = luma(middle);
    float nw = luma(tap(uv - px)), ne = luma(tap(uv + float2(px.x, -px.y)));
    float sw = luma(tap(uv + float2(-px.x, px.y))), se = luma(tap(uv + px));
    float lo = min(m, min(min(nw, ne), min(sw, se))), hi = max(m, max(max(nw, ne), max(sw, se)));
    if (hi - lo < max(1.0 / 32, hi / 8)) return float4(middle, 1);
    float2 dir = float2((sw + se) - (nw + ne), (nw + sw) - (ne + se));
    float bias = max((nw + ne + sw + se) * (0.25 / 8), 1.0 / 128);
    dir = clamp(dir / (min(abs(dir.x), abs(dir.y)) + bias), -8, 8) * px;
    float3 close = 0.5 * (tap(uv - dir / 6) + tap(uv + dir / 6));
    float3 wide = 0.5 * close + 0.25 * (tap(uv - dir / 2) + tap(uv + dir / 2));
    float w = luma(wide);
    return float4(w < lo || w > hi ? close : wide, 1);
}
)";

// each pixel against the four about it, less where they already differ much, and never past the range they span: no
// light seams along edges
constexpr const char* kSharpenHlsl = R"(
cbuffer B : register(b1) { float4 params; };  // x how much
Texture2D img : register(t0);
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float3 at(int2 p) {
    uint w, h;
    img.GetDimensions(w, h);
    return img.Load(int3(clamp(p, 0, int2(w, h) - 1), 0)).rgb;
}
float4 psmain(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    float3 c = at(p), n = at(p - int2(0, 1)), s = at(p + int2(0, 1)), w = at(p - int2(1, 0)), e = at(p + int2(1, 0));
    float3 low = min(c, min(min(n, s), min(w, e))), high = max(c, max(max(n, s), max(w, e)));
    float3 room = sqrt(saturate(min(low, 1 - high) / max(high, 1e-4)));
    float3 sharp = c + (c * 4 - n - s - w - e) * room * params.x;
    return float4(clamp(sharp, low, high), 1);
}
)";

constexpr const char* kColoursHlsl = R"(
cbuffer B : register(b1) { float4 params; };  // exponent, contrast, brightness, saturation
Texture2D img : register(t0);
SamplerState point_s : register(s1);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 psmain(O i) : SV_Target {
    float3 c = pow(saturate(img.SampleLevel(point_s, i.uv, 0).rgb), params.x);
    c = (c - 0.5) * params.y + 0.5 + params.z;
    float3 grey = dot(c, float3(0.299, 0.587, 0.114)).xxx;
    c = lerp(grey, c, params.w);
    return float4(saturate(c), 1);
}
)";

// a picture of that size and format, made again when they changed
bool Ensure(gpu::RenderContext& ctx, gpu::Picture*& p, uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
    if (p && (p->w != w || p->h != h || p->fmt != fmt)) {
        ctx.ReleasePicture(p);
        p = nullptr;
    }
    if (!p) p = ctx.MakePicture(w, h, fmt);
    return p;
}

template <class Target>
bool Run(gpu::RenderContext& ctx, const char* hlsl, const char* ps, const gpu::Picture& in, const float (&params)[4],
         Target& out, gpu::PassBlend blend = gpu::PassBlend::None) {
    return ctx.RunPass({.hlsl = hlsl, .ps = ps, .in = {&in}, .constants = params, .bytes = sizeof(params), .blend = blend},
                       out);
}

}  // namespace

void Look::Bloom(gpu::RenderContext& ctx, gpu::TargetBase& scene, uint32_t level,
                 const std::vector<std::array<int32_t, 4>>& where) {
    if (bloom_failed_) return;
    bool high = level >= 2;
    float threshold = high ? 0.62f : 0.78f, strength = high ? 0.30f : 0.15f;
    gpu::Picture* in = ctx.ReadTarget(scene);
    if (!in) return;
    uint32_t w = std::max(in->w / 4, 1u), h = std::max(in->h / 4, 1u);
    float down = 1.0f / float(h);
    float across = down / widescreen::FrameAspect();  // as far on the screen as down
    bool done = Ensure(ctx, small_[0], w, h, DXGI_FORMAT_R8G8B8A8_UNORM) &&
                Ensure(ctx, small_[1], w, h, DXGI_FORMAT_R8G8B8A8_UNORM) &&
                Run(ctx, kBloomHlsl, "ps_bright", *in, {1.0f / float(in->w), 1.0f / float(in->h), threshold, 0}, *small_[0]) &&
                Run(ctx, kBloomHlsl, "ps_blur", *small_[0], {across, 0, 0, 0}, *small_[1]) &&
                Run(ctx, kBloomHlsl, "ps_blur", *small_[1], {0, down, 0, 0}, *small_[0]);
    const float add[4] = {0, 0, strength, 0};
    for (const auto& r : where) {
        done = done && ctx.RunPass({.hlsl = kBloomHlsl, .ps = "ps_add", .in = {small_[0]}, .constants = add,
                                    .bytes = sizeof(add), .blend = gpu::PassBlend::Add, .rect = {r[0], r[1], r[2], r[3]}},
                                   scene);
    }
    if (done) return;
    LOGE("bloom: failed at %ux%u, the scene is shown without it", in->w, in->h);
    bloom_failed_ = true;
}

gpu::Picture* Look::Fxaa(gpu::RenderContext& ctx, gpu::Picture& in) {
    if (fxaa_failed_) return nullptr;
    if (Ensure(ctx, smoothed_, in.w, in.h, in.fmt) &&
        Run(ctx, kFxaaHlsl, "psmain", in, {1.0f / float(in.w), 1.0f / float(in.h), 0, 0}, *smoothed_)) {
        return smoothed_;
    }
    LOGE("fxaa: failed at %ux%u, the frame is shown without it", in.w, in.h);
    fxaa_failed_ = true;
    return nullptr;
}

gpu::Picture* Look::Sharpen(gpu::RenderContext& ctx, gpu::Picture& in, uint32_t level) {
    if (sharpen_failed_) return nullptr;
    if (Ensure(ctx, sharp_, in.w, in.h, in.fmt) &&
        Run(ctx, kSharpenHlsl, "psmain", in, {level >= 2 ? 0.6f : 0.3f, 0, 0, 0}, *sharp_)) {
        return sharp_;
    }
    LOGE("sharpening: failed at %ux%u, the frame is shown without it", in.w, in.h);
    sharpen_failed_ = true;
    return nullptr;
}

bool Look::Original() {
    const Options& o = g_options;
    return !o.crt_colours && o.brightness == 50 && o.contrast == 100 && o.gamma == 100 && o.saturation == 100;
}

gpu::Picture* Look::Colours(gpu::RenderContext& ctx, gpu::Picture& in) {
    const Options& o = g_options;
    if (Original() || colours_failed_) return nullptr;
    // the game was made on TVs, about 2.5 where a PC's display is 2.2
    float exponent = 100.0f / float(std::clamp(o.gamma, 50u, 200u)) * (o.crt_colours ? 2.5f / 2.2f : 1.0f);
    const float params[4] = {exponent, float(std::clamp(o.contrast, 50u, 150u)) / 100,
                             float(std::min(o.brightness, 100u)) / 100 - 0.5f, float(std::min(o.saturation, 200u)) / 100};
    if (Ensure(ctx, coloured_, in.w, in.h, in.fmt) && Run(ctx, kColoursHlsl, "psmain", in, params, *coloured_)) {
        return coloured_;
    }
    LOGE("picture: the colours failed at %ux%u, the frame is shown as it is", in.w, in.h);
    colours_failed_ = true;
    return nullptr;
}
