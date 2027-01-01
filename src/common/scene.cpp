// See scene.h. How each works:
//
// - Temporal smoothing: the scene is drawn a part of a pixel aside each frame, and added to the frames before, moved by
//   where the camera went. What moves by itself is drawn unmoved and takes nothing from the past.
// - Motion blur: each pixel is spread along the way the camera moved it in a step of the game, whatever the display's
//   rate. What moves by itself stays sharp, the player's own ship with it, and doesn't spread over what is behind it.
// - What moves by itself is known by what its draws, one after the other, changed in the depth buffer.
#include "common/scene.h"

#include <algorithm>
#include <cmath>

#include "common/options.h"
#include "core/log.h"
#include "gpu/texture.h"

using interpolation::Inverse;
using interpolation::Matrix;
using interpolation::Mul;

namespace {

constexpr const char* kHlsl = R"(
cbuffer B : register(b1) {
    float4 rect;    // the view in the depth picture's pixels: left, top, width, height
    float4 camera;  // half width and height at distance 1, depth's scale and offset
    float4 a;
    row_major float4x4 back;  // from the view's space to the last frame's clip space
};
Texture2D t0 : register(t0);
Texture2D t1 : register(t1);
Texture2D t2 : register(t2);
Texture2D t3 : register(t3);
SamplerState linear_s : register(s0);
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
int2 inside(int2 p) { return clamp(p, int2(rect.xy), int2(rect.xy + rect.zw) - 1); }
// the depth buffer has 1 at the near plane, 0 at the far one
float distance_of(float r) { return camera.w / min(1 - r - camera.z, -1e-6); }
float depth(Texture2D t, int2 p) { return distance_of(t.Load(int3(inside(p), 0)).r); }
float3 place(float2 p, float d) {
    float2 c = (p - rect.xy) / rect.zw * float2(2, -2) + float2(-1, 1);
    return float3(c * camera.xy * d, d);
}
float grain(float2 p) { return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715)))); }
// how much closer the depth comes for each pixel along s: the way of the flatter side, so edges don't count
float slope(Texture2D t, int2 p, int2 s, float d) {
    float to = depth(t, p + s) - d, from = d - depth(t, p - s);
    return abs(to) < abs(from) ? to : from;
}

float4 ps_copy(float4 p : SV_Position) : SV_Target { return t0.Load(int3(p.xy, 0)); }
float4 ps_opaque(float4 p : SV_Position) : SV_Target { return float4(t0.Load(int3(p.xy, 0)).rgb, 1); }
float4 ps_none() : SV_Target { return 0; }

// ---- ambient occlusion, at half size. t0 the depth. a: reach as a part of the distance, strength, near and far of its fading
float4 ps_occlude(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy) * 2;
    float d = depth(t0, p);
    float seen = saturate((a.w - d) / (a.w - a.z));
    if (seen <= 0) return 1;
    float3 at = place(p + 0.5, d);
    float dx = slope(t0, p, int2(1, 0), d), dy = slope(t0, p, int2(0, 1), d);
    float3 along = place(p + float2(1.5, 0.5), d + dx) - at, down = place(p + float2(0.5, 1.5), d + dy) - at;
    float3 normal = normalize(cross(along, down));
    normal *= -sign(dot(normal, at));
    float wide = rect.w * 0.5 / camera.y;  // pixels for a unit at distance 1
    float reach = a.x * wide, far_off = a.x * d;
    if (reach < 2) return 1;
    const int kSamples = 14;
    float turn = grain(pos.xy) * 6.2831853, hidden = 0;
    for (int i = 0; i < kSamples; i++) {
        float far = (i + 0.5) / kSamples, angle = turn + i * 2.3999632;
        int2 q = p + int2(float2(cos(angle), sin(angle)) * far * reach);
        if (any(q != inside(q))) continue;
        float3 to = place(q + 0.5, depth(t0, q)) - at;
        float len2 = dot(to, to), up = dot(to, normal) - 0.05 * far_off;
        float close = saturate(1 - len2 / (far_off * far_off));
        hidden += close * max(up, 0) / sqrt(len2 + 1e-6 * d * d);
    }
    return 1 - saturate(hidden / kSamples * a.y) * seen;
}
// t0 the shade at half size, t1 the depth. a: a step
float4 ps_even(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy), way = int2(a.xy);
    float d = depth(t1, p * 2), sum = 0, all = 0;
    for (int i = -4; i <= 4; i++) {
        int2 q = inside((p + way * i) * 2);
        float k = exp(-i * i / 8.0) * saturate(1 - abs(depth(t1, q) - d) / (0.03 * d));
        sum += k * t0.Load(int3(q / 2, 0)).r;
        all += k;
    }
    return sum / max(all, 1e-4);
}
// back to full size by the four around, those at this pixel's own depth
float4 ps_shade(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    float d = depth(t1, p), sum = 0, all = 0;
    float2 h = (pos.xy - 1) / 2;
    int2 q0 = int2(floor(h));
    float2 f = h - q0;
    for (int i = 0; i < 4; i++) {
        int2 o = int2(i & 1, i >> 1), q = inside((q0 + o) * 2);
        float2 w = o ? f : 1 - f;
        float k = (w.x * w.y + 0.01) / (0.05 + abs(depth(t1, q) - d) / (0.02 * d));
        sum += k * t0.Load(int3(q / 2, 0)).r;
        all += k;
    }
    return float4((sum / all).xxx, 1);
}

// ---- what moves. t0 the depth, t1 the one before it was drawn
float4 ps_mark(float4 p : SV_Position) : SV_Target {
    float now = t0.Load(int3(p.xy, 0)).r;
    clip(now != t1.Load(int3(p.xy, 0)).r ? 1 : -1);
    return now;
}
// with t1 the depth, t3 that of what moved: whether it is still what is seen there
bool moved(int2 p) {
    float m = t3.Load(int3(p, 0)).r;
    return m > 0 && m == t1.Load(int3(p, 0)).r;
}

// ---- temporal smoothing. t0 the scene, t1 the depth, t2 the past with its distances, t3 as moved has it.
// a: 1 over the past picture's size, the past's share, 1 when there is one
float3 mixed(float3 c) { return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25))); }
float3 unmixed(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
float4 ps_smooth(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    float3 now = t0.Load(int3(p, 0)).rgb;
    float3 low = 1e9, high = -1e9, mean = 0, square = 0;
    float near = 1e9;
    bool moves = false;
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++) {
            int2 q = inside(p + int2(x, y));
            float3 c = mixed(t0.Load(int3(q, 0)).rgb);
            mean += c / 9;
            square += c * c / 9;
            near = min(near, depth(t1, q));
            moves = moves || moved(q);
        }
    float d = depth(t1, p);
    float4 fresh = float4(now, d);
    if (a.w <= 0 || moves) return fresh;
    float4 then = mul(float4(place(pos.xy, near), 1), back);
    if (then.w <= 0) return fresh;
    float2 uv = then.xy / then.w * float2(0.5, -0.5) + 0.5;
    if (any(uv != saturate(uv))) return fresh;
    float2 at = clamp(rect.xy + uv * rect.zw, rect.xy + 1, rect.xy + rect.zw - 1);
    // the past through a sharp filter (Catmull-Rom, its corners left out), or it would get softer every frame
    float2 c = floor(at - 0.5) + 0.5, f = at - c;
    float2 w0 = f * (-0.5 + f * (1 - 0.5 * f)), w1 = 1 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f), w12 = w1 + w2;
    float2 m = (c + w2 / w12) * a.xy, l = (c - 1) * a.xy, r = (c + 2) * a.xy;
    float4 past = t2.SampleLevel(linear_s, m, 0) * (w12.x * w12.y) + t2.SampleLevel(linear_s, float2(l.x, m.y), 0) * (w0.x * w12.y) +
                  t2.SampleLevel(linear_s, float2(r.x, m.y), 0) * (w3.x * w12.y) + t2.SampleLevel(linear_s, float2(m.x, l.y), 0) * (w12.x * w0.y) +
                  t2.SampleLevel(linear_s, float2(m.x, r.y), 0) * (w12.x * w3.y);
    past /= w12.x * w12.y + (w0.x + w3.x) * w12.y + (w0.y + w3.y) * w12.x;
    // what stood nearer there has gone: this was behind it
    float was = t2.SampleLevel(linear_s, at * a.xy, 0).a;
    if (was < then.w * 0.85) return fresh;
    // no colour that isn't about here now
    float3 spread = sqrt(max(square - mean * mean, 0)) * 1.25 + 0.004, h = mixed(saturate(past.rgb)) - mean;
    float over = max(max(abs(h.x / spread.x), abs(h.y / spread.y)), abs(h.z / spread.z));
    float3 old = unmixed(mean + h / max(over, 1));
    return float4(lerp(now, old, a.z), d);
}

// ---- motion blur. t0 the scene, t1 the depth, t3 as moved has it. a: the part of a step it covers, the most in pixels
float4 ps_motion(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    float3 now = t0.Load(int3(p, 0)).rgb;
    float4 same = float4(now, 1);
    if (moved(p)) return same;
    float4 then = mul(float4(place(pos.xy, depth(t1, p)), 1), back);
    if (then.w <= 0) return same;
    float2 way = (pos.xy - rect.xy - (then.xy / then.w * float2(0.5, -0.5) + 0.5) * rect.zw) * a.x;
    float len = length(way);
    if (len < 1) return same;
    way *= min(len, a.y) / len;
    const int kSamples = 16;
    float aside = grain(pos.xy), all = 1;
    float3 sum = now;
    for (int i = 0; i < kSamples; i++) {
        int2 q = inside(int2(floor(pos.xy + way * ((i + aside) / kSamples - 0.5))));
        if (moved(q)) continue;
        sum += t0.Load(int3(q, 0)).rgb;
        all += 1;
    }
    return float4(sum / all, 1);
}

)";

float Halton(uint32_t i, uint32_t base) {
    float f = 1, r = 0;
    for (; i; i /= base) {
        f /= float(base);
        r += f * float(i % base);
    }
    return r;
}

bool Ensure(gpu::RenderContext& ctx, gpu::Picture*& p, uint32_t w, uint32_t h, DXGI_FORMAT fmt) {
    if (p && (p->w != w || p->h != h || p->fmt != fmt)) {
        ctx.ReleasePicture(p);
        p = nullptr;
    }
    if (!p) p = ctx.MakePicture(w, h, fmt);
    return p;
}

constexpr uint32_t kMostRuns = 48;  // of what moves a frame: each costs a copy of the depth
constexpr uint32_t kSteps = 8;      // of the moves within a pixel

}  // namespace

bool Scene::Smooths() { return g_options.temporal && !g_options.stereo; }
bool Scene::Marks() { return Smooths() || g_options.motion_blur; }
bool Scene::Wanted() { return g_options.bloom || g_options.occlusion || Marks(); }

float Scene::View::Far() const { return depth_scale > 1 ? -depth_offset / (depth_scale - 1) : 1e9f; }

// a camera put elsewhere: turned by over 25 degrees or gone further than any ship flies in a frame
bool Scene::Cut(const View& a, const View& b) {
    double dot = 0, way = 0;
    for (size_t i = 0; i < 3; i++) {
        dot += double(a.sight.forward[i]) * double(b.sight.forward[i]);
        way += std::pow(double(a.sight.eye[i]) - double(b.sight.eye[i]), 2);
    }
    return dot < 0.9 || std::sqrt(way) > 0.02 * double(a.Far());
}

const Scene::View* Scene::Same(const std::vector<View>& in, const View& v) {
    auto at = std::find_if(in.begin(), in.end(), [&](const View& o) { return v.SamePlace(o); });
    return at == in.end() ? nullptr : &*at;
}

// from the view's space, as place() in the shader has it, to where a point was in the frame seen by then
std::array<float, 16> Scene::Back(const View& v, const Matrix& then) {
    Matrix inverse;
    std::array<float, 16> out{};
    if (!Inverse(v.sight.seen, inverse)) return out;
    Matrix p{};
    p[0] = 1 / double(v.half_w), p[5] = 1 / double(v.half_h);
    p[10] = double(v.depth_scale), p[11] = double(v.depth_offset), p[14] = 1;
    Matrix m = Mul(Mul(then, inverse), p);
    for (size_t r = 0; r < 4; r++)
        for (size_t c = 0; c < 4; c++) out[c * 4 + r] = float(m[r * 4 + c]);
    return out;
}

Scene::Constants Scene::Of(const View& v, uint32_t pw, uint32_t ph) const {
    float x = float(pw) / gw_, y = float(ph) / gh_;
    Constants c{};
    c.rect[0] = std::round(float(v.x) * x), c.rect[1] = std::round(float(v.y) * y);
    c.rect[2] = std::min(std::round(float(v.w) * x), float(pw) - c.rect[0]);
    c.rect[3] = std::min(std::round(float(v.h) * y), float(ph) - c.rect[1]);
    c.camera[0] = v.half_w, c.camera[1] = v.half_h, c.camera[2] = v.depth_scale, c.camera[3] = v.depth_offset;
    return c;
}

Scene::Rect Scene::RectOf(const Constants& c) {
    return {int32_t(c.rect[0]), int32_t(c.rect[1]), int32_t(c.rect[0] + c.rect[2]), int32_t(c.rect[1] + c.rect[3])};
}

template <class Target>
bool Scene::Run(gpu::RenderContext& ctx, const char* ps, std::array<const gpu::Picture*, 4> in, const Constants& c,
                Target& out, gpu::PassBlend blend, bool whole) {
    Rect r = whole ? Rect{} : RectOf(c);
    return ctx.RunPass({.hlsl = kHlsl, .ps = ps, .in = {in[0], in[1], in[2], in[3]}, .constants = &c, .bytes = sizeof(c),
                        .blend = blend, .rect = {r[0], r[1], r[2], r[3]}},
                       out);
}

// the marks of what moved, bare at first in each frame
bool Scene::ClearMoving(gpu::RenderContext& ctx, uint32_t w, uint32_t h) {
    if (!Now().moving_clear) {
        Now().moving_clear = Ensure(ctx, Now().moving, w, h, DXGI_FORMAT_R32_FLOAT) &&
                             Run(ctx, "ps_none", {}, Constants{}, *Now().moving, gpu::PassBlend::None, true);
    }
    return Now().moving_clear;
}

bool Scene::EndMoved(gpu::RenderContext& ctx, gpu::TargetBase& ds) {
    Now().moved = false;
    gpu::Picture* depth = ctx.ReadTarget(ds);
    if (!depth || !Now().before) return false;
    if (!ClearMoving(ctx, depth->w, depth->h) ||
        !Run(ctx, "ps_mark", {depth, Now().before}, Of(Now().of, depth->w, depth->h), *Now().moving)) {
        failed_ = true;
    }
    return true;
}

bool Scene::Bound(gpu::RenderContext& ctx, const gpu::State& s, gpu::TargetBase* rt, gpu::TargetBase* ds,
                  const DrawInfo& d) {
    if (failed_ || !d.scene || !rt || !ds) return false;
    replay_ = d.replay;
    uint32_t w = 0, h = 0;
    gpu::SurfaceSize(s.rt, w, h);
    gw_ = float(std::max(w, 1u));
    gh_ = float(std::max(h, 1u));
    rt_ = s.rt;
    zs_ = s.zs;
    const auto& m = d.projection;
    View here{s.viewport.x, s.viewport.y, s.viewport.w, s.viewport.h, d.sight};
    here.half_w = std::abs(m[11] / m[0]), here.half_h = std::abs(m[11] / m[5]);
    here.depth_scale = m[10] / m[11], here.depth_offset = m[14];
    here.draws = 1;
    // the one most is drawn with counts: a sky or a cockpit may have its own
    auto v = std::find_if(Now().views.begin(), Now().views.end(), [&](const View& o) {
        return o.SamePlace(here) && o.half_w == here.half_w && o.half_h == here.half_h && o.depth_scale == here.depth_scale &&
               o.sight.eye == here.sight.eye && o.sight.forward == here.sight.forward;
    });
    if (v != Now().views.end()) v->draws++;
    else if (Now().views.size() < 64) Now().views.push_back(here);
    if (!Marks()) return false;
    bool used = false, moves = !d.still;
    if (Now().moved && (!moves || !here.SamePlace(Now().of))) used = EndMoved(ctx, *ds);
    if (failed_ || !moves || Now().moved || Now().runs >= kMostRuns) return used;
    gpu::Picture* depth = ctx.ReadTarget(*ds);
    if (depth && Ensure(ctx, Now().before, depth->w, depth->h, DXGI_FORMAT_R32_FLOAT) &&
        Run(ctx, "ps_copy", {depth}, Constants{}, *Now().before, gpu::PassBlend::None, true)) {
        Now().moved = true;
        Now().of = here;
        Now().runs++;
    }
    return true;
}

void Scene::Shift(const DrawInfo& d, float (&view)[4]) const {
    if (failed_ || !Smooths() || !d.scene || !d.still) return;
    view[0] += Halton(step_[replay_] % kSteps + 1, 2) - 0.5f;
    view[1] += Halton(step_[replay_] % kSteps + 1, 3) - 0.5f;
}

void Scene::Occlusion(gpu::RenderContext& ctx, gpu::TargetBase& rt, gpu::TargetBase& ds, const View& v) {
    gpu::Picture* depth = ctx.ReadTarget(ds);
    if (!depth) return;
    Constants c = Of(v, depth->w, depth->h), across = c, down = c;
    float away = v.Far();
    c.a[0] = 0.045f, c.a[1] = g_options.occlusion >= 2 ? 3.2f : 1.6f, c.a[2] = away * 0.2f, c.a[3] = away * 0.5f;
    across.a[0] = 1, down.a[1] = 1;
    uint32_t w = (depth->w + 1) / 2, h = (depth->h + 1) / 2;
    constexpr auto kNone = gpu::PassBlend::None;
    bool done = Ensure(ctx, half_[0], w, h, DXGI_FORMAT_R8_UNORM) && Ensure(ctx, half_[1], w, h, DXGI_FORMAT_R8_UNORM) &&
                Run(ctx, "ps_occlude", {depth}, c, *half_[0], kNone, true) &&
                Run(ctx, "ps_even", {half_[0], depth}, across, *half_[1], kNone, true) &&
                Run(ctx, "ps_even", {half_[1], depth}, down, *half_[0], kNone, true) &&
                Run(ctx, "ps_shade", {half_[0], depth}, c, rt, gpu::PassBlend::Multiply);
    if (!done) failed_ = true;
}

void Scene::Smooth(gpu::RenderContext& ctx, gpu::TargetBase& rt, gpu::TargetBase& ds, const std::vector<View>& views) {
    Past& past = past_[replay_][Now().parts % kParts];
    gpu::Picture* scene = ctx.CopyTarget(rt);
    gpu::Picture* depth = ctx.ReadTarget(ds);
    if (!scene || !depth) return;
    gpu::Picture* old = past.picture[past.newest];
    bool fits = old && old->w == scene->w && old->h == scene->h;
    uint32_t next = past.newest ^ 1;
    if (!Ensure(ctx, past.picture[next], scene->w, scene->h, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
        !ClearMoving(ctx, scene->w, scene->h)) {
        failed_ = true;
        return;
    }
    gpu::Picture& out = *past.picture[next];
    for (const View& v : views) {
        struct {
            Constants c;
            std::array<float, 16> back;
        } all{Of(v, scene->w, scene->h), {}};
        const View* was = fits ? Same(past.views, v) : nullptr;
        if (was && Cut(v, *was)) was = nullptr;
        if (was) all.back = Back(v, was->sight.seen);
        all.c.a[0] = 1 / float(scene->w), all.c.a[1] = 1 / float(scene->h), all.c.a[2] = 0.88f, all.c.a[3] = was != nullptr;
        Rect r = RectOf(all.c);
        bool done = ctx.RunPass({.hlsl = kHlsl, .ps = "ps_smooth", .in = {scene, depth, fits ? old : Now().moving, Now().moving},
                                 .constants = &all, .bytes = sizeof(all), .rect = {r[0], r[1], r[2], r[3]}},
                                out) &&
                    Run(ctx, "ps_opaque", {&out}, all.c, rt, gpu::PassBlend::Over);
        if (!done) failed_ = true;
    }
    past.newest = next;
    past.views = views;
}

void Scene::Motion(gpu::RenderContext& ctx, gpu::TargetBase& rt, gpu::TargetBase& ds, const View& v) {
    Matrix then = v.sight.step;
    if (!replay_) {
        const View* was = Same(last_[Now().parts % kParts], v);
        if (!was || Cut(v, *was)) return;
        then = was->sight.seen;
    } else if (!v.sight.stepped) {
        return;
    }
    gpu::Picture* scene = ctx.CopyTarget(rt);
    gpu::Picture* depth = ctx.ReadTarget(ds);
    if (!scene || !depth) return;
    struct {
        Constants c;
        std::array<float, 16> back;
    } all{Of(v, scene->w, scene->h), Back(v, then)};
    bool strong = g_options.motion_blur >= 2;
    all.c.a[0] = strong ? 0.9f : 0.45f, all.c.a[1] = all.c.rect[3] / (strong ? 14 : 28);
    Rect r = RectOf(all.c);
    if (!ClearMoving(ctx, scene->w, scene->h) ||
        !ctx.RunPass({.hlsl = kHlsl, .ps = "ps_motion", .in = {scene, depth, nullptr, Now().moving}, .constants = &all,
                      .bytes = sizeof(all), .blend = gpu::PassBlend::Over, .rect = {r[0], r[1], r[2], r[3]}},
                     rt)) {
        failed_ = true;
    }
}

gpu::TargetBase* Scene::Drawn(gpu::RenderContext& ctx, bool replay, std::vector<Rect>& where) {
    replay_ = replay;
    where.clear();
    std::vector<View> views;
    for (const View& v : Now().views) {
        auto at = std::find_if(views.begin(), views.end(), [&](const View& o) { return o.SamePlace(v); });
        if (at == views.end()) views.push_back(v);
        else if (v.draws > at->draws) *at = v;
    }
    gpu::TargetBase* rt = views.empty() ? nullptr : ctx.FindTarget(rt_, false);
    gpu::TargetBase* ds = rt ? ctx.FindTarget(zs_, true) : nullptr;
    if (rt && ds && !failed_) {
        if (Now().moved) EndMoved(ctx, *ds);
        if (g_options.occlusion)
            for (const View& v : views)
                if (!failed_) Occlusion(ctx, *rt, *ds, v);
        if (Smooths() && !failed_) Smooth(ctx, *rt, *ds, views);
        if (g_options.motion_blur)
            for (const View& v : views)
                if (!failed_) Motion(ctx, *rt, *ds, v);
        if (failed_) LOGE("scene effects: a pass failed, the scene is shown without them");
    }
    if (rt && !told_) {
        told_ = true;
        LOGI("scene effects: %zu views of %zu cameras, the first %ux%u with %u draws, from %.3g to %.3g away", views.size(),
             Now().views.size(), views[0].w, views[0].h, views[0].draws,
             double(-views[0].depth_offset / views[0].depth_scale), double(views[0].Far()));
    }
    if (rt) {
        gpu::Picture* p = ctx.ReadTarget(*rt);
        if (p)
            for (const View& v : views) where.push_back(RectOf(Of(v, p->w, p->h)));
    }
    if (!Smooths())
        for (auto& of : past_)
            for (Past& p : of) p.views.clear();
    if (!replay_) last_[Now().parts % kParts] = views;
    Now().EndPart();
    step_[replay_]++;
    return rt;
}
