#pragma once
#include <atomic>
#include <vector>

#include "common/interpolation.h"
#include "common/look.h"
#include "common/scene.h"
#include "common/smaa.h"
#include "common/stereo.h"
#include "gpu/render_hooks.h"

// What is done to the 3D scene and to the finished frame, on the render thread. Widescreen's render hooks call it, as
// there is one set of them for all.
class PictureWork {
public:
    void Reset();
    // a draw's targets are bound; true when passes were run
    bool Bound(gpu::RenderContext& ctx, const gpu::State& s, gpu::TargetBase* rt, gpu::TargetBase* ds,
               interpolation::Interpolator& between);
    void Viewport(float (&view)[4]) const { scene_.Shift(draw_, view); }
    void Begin(bool replay) { scene_.Begin(replay); }
    // the 3D is drawn, the HUD comes next
    void SceneDrawn(gpu::RenderContext& ctx, bool replay);
    // the first of two eyes' frame is in t
    void LeftDrawn(gpu::RenderContext& ctx, gpu::TargetBase* t);
    // RenderHooks::Frame
    gpu::Picture* Frame(gpu::RenderContext& ctx, gpu::TargetBase& t, uint32_t eye);
    gpu::RenderHooks::Split Shown() const { return shown_; }

private:
    // with its edges smoothed and the player's colours: in itself when there is nothing to do
    gpu::Picture& Finish(gpu::RenderContext& ctx, gpu::Picture& in);

    Smaa smaa_;
    Look look_;
    Scene scene_;
    Scene::DrawInfo draw_;  // the one under way
    std::vector<Scene::Rect> where_;
    Stereo stereo_;
    std::atomic<gpu::RenderHooks::Split> shown_{gpu::RenderHooks::Split::No};
};
