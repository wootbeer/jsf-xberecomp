#include "common/stereo.h"

#include <algorithm>

#include "common/options.h"
#include "core/log.h"

namespace {

constexpr float kDepths[] = {0.004f, 0.007f, 0.011f, 0.016f, 0.022f};
constexpr float kPlanes[] = {0.6f, 1.0f, 1.6f};

// x: 0 as it is, 1 side by side, 2 side by side in their own shape, for VR viewers, 3 red and cyan glasses, by Dubois's
// matrices
constexpr const char* kStereoHlsl = R"(
cbuffer B : register(b1) { float4 params; };
Texture2D left_eye : register(t0);
Texture2D right_eye : register(t1);
SamplerState linear_s : register(s0);
struct O { float4 p : SV_Position; float2 uv : TEXCOORD0; };
O vs(uint id : SV_VertexID) {
    O o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 psmain(O i) : SV_Target {
    float2 uv = i.uv;
    float3 l = left_eye.SampleLevel(linear_s, uv, 0).rgb;
    if (params.x < 0.5) return float4(l, 1);
    if (params.x > 2.5) {
        float3 r = right_eye.SampleLevel(linear_s, uv, 0).rgb;
        float3 c = float3(dot(l, float3(0.437, 0.449, 0.164)) + dot(r, float3(-0.011, -0.032, -0.007)),
                          dot(l, float3(-0.062, -0.062, -0.024)) + dot(r, float3(0.377, 0.761, 0.009)),
                          dot(l, float3(-0.048, -0.050, -0.017)) + dot(r, float3(-0.026, -0.093, 1.234)));
        return float4(saturate(c), 1);
    }
    bool right = uv.x >= 0.5;
    uv.x = uv.x * 2 - (right ? 1 : 0);
    if (params.x > 1.5) uv.y = uv.y * 2 - 0.5;
    if (uv.y < 0 || uv.y > 1) return float4(0, 0, 0, 1);
    float3 a = left_eye.SampleLevel(linear_s, uv, 0).rgb, b = right_eye.SampleLevel(linear_s, uv, 0).rgb;
    return float4(right ? b : a, 1);
}
)";

template <size_t N>
float Pick(const float (&values)[N], uint32_t at) {
    return values[std::min(size_t(at), N - 1)];
}

}  // namespace

bool Stereo::On() { return g_options.stereo != 0; }
float Stereo::Depth() {
    // much of it shows double through red and cyan glasses
    return Pick(kDepths, g_options.stereo_depth) * (g_options.stereo == 3 ? 0.6f : 1.0f);
}
gpu::RenderHooks::Split Stereo::Side() {
    using Split = gpu::RenderHooks::Split;
    return g_options.stereo == 1 ? Split::Halves : g_options.stereo == 2 ? Split::HalvesInShape : Split::No;
}
float Stereo::Plane() { return Pick(kPlanes, g_options.stereo_pop); }

gpu::Picture* Stereo::Fitting(gpu::RenderContext& ctx, gpu::Picture*& p, const gpu::Picture& like) {
    if (p && (p->w != like.w || p->h != like.h || p->fmt != like.fmt)) {
        ctx.ReleasePicture(p);
        p = nullptr;
    }
    if (!p) p = ctx.MakePicture(like.w, like.h, like.fmt);
    return p;
}

void Stereo::KeepLeft(gpu::RenderContext& ctx, gpu::Picture& left) {
    float params[4] = {};
    gpu::PassInfo pass;
    pass.hlsl = kStereoHlsl;
    pass.in[0] = pass.in[1] = &left;
    pass.constants = params;
    pass.bytes = sizeof(params);
    if (failed_ || (Fitting(ctx, left_, left) && ctx.RunPass(pass, *left_))) return;
    LOGE("3D: the eyes' pictures can't be put together");
    failed_ = true;
}

gpu::Picture* Stereo::Compose(gpu::RenderContext& ctx, gpu::Picture& right) {
    if (failed_ || !left_) return nullptr;
    float params[4] = {float(std::min(g_options.stereo, 3u))};
    gpu::PassInfo pass;
    pass.hlsl = kStereoHlsl;
    pass.in[0] = left_;
    pass.in[1] = &right;
    pass.constants = params;
    pass.bytes = sizeof(params);
    return Fitting(ctx, out_, right) && ctx.RunPass(pass, *out_) ? out_ : nullptr;
}
