#include "common/picture.h"

#include "common/options.h"
#include "common/screenshot.h"

void PictureWork::Reset() {
    smaa_.Reset();
    look_.Reset();
    scene_.Reset();
    stereo_.Reset();
    screenshot::Reset();
}

bool PictureWork::Bound(gpu::RenderContext& ctx, const gpu::State& s, gpu::TargetBase* rt, gpu::TargetBase* ds,
                        interpolation::Interpolator& between) {
    draw_ = {};
    if (!Scene::Wanted() || s.note[0] != interpolation::kScene) return false;
    draw_.replay = between.Replaying();
    draw_.scene = s.rs[gpu::kRsZEnable] == 1 &&  // 2 is a w-buffer, whose depth is another
                   s.simple[gpu::kMZWriteEnable >> 2] && between.See(s, draw_.sight);
    if (!draw_.scene) return false;
    draw_.projection = s.transforms[3];
    // a program's draw has the wide view after its projection
    if (s.vs_handle & 1) draw_.projection[0] *= interpolation::Narrowed(s);
    draw_.still = Scene::Marks() && between.Still(s);
    return scene_.Bound(ctx, s, rt, ds, draw_);
}

void PictureWork::SceneDrawn(gpu::RenderContext& ctx, bool replay) {
    draw_ = {};
    if (!Scene::Wanted()) return scene_.Begin(replay);
    gpu::TargetBase* scene = scene_.Drawn(ctx, replay, where_);
    if (scene && g_options.bloom) look_.Bloom(ctx, *scene, g_options.bloom, where_);
}

gpu::Picture& PictureWork::Finish(gpu::RenderContext& ctx, gpu::Picture& in) {
    gpu::Picture* smoothed = nullptr;
    if (g_options.smaa == Options::kFxaa) smoothed = look_.Fxaa(ctx, in);
    else if (g_options.smaa) smoothed = smaa_.Apply(ctx, in, g_options.smaa);
    gpu::Picture* sharp = g_options.sharpen ? look_.Sharpen(ctx, smoothed ? *smoothed : in, g_options.sharpen) : nullptr;
    gpu::Picture& frame = sharp ? *sharp : smoothed ? *smoothed : in;
    gpu::Picture* coloured = look_.Colours(ctx, frame);
    return coloured ? *coloured : frame;
}

void PictureWork::LeftDrawn(gpu::RenderContext& ctx, gpu::TargetBase* t) {
    gpu::Picture* left = t ? ctx.ReadTarget(*t) : nullptr;
    if (left) stereo_.KeepLeft(ctx, Finish(ctx, *left));
}

gpu::Picture* PictureWork::Frame(gpu::RenderContext& ctx, gpu::TargetBase& t, uint32_t eye) {
    using Split = gpu::RenderHooks::Split;
    bool nothing = !g_options.smaa && !g_options.sharpen && look_.Original() && !eye && !screenshot::Wanted();
    if (nothing) {
        shown_ = Split::No;
        return nullptr;
    }
    gpu::Picture* target = ctx.ReadTarget(t);
    if (!target) return nullptr;
    gpu::Picture* frame = &Finish(ctx, *target);
    Split split = Split::No;
    if (eye) {
        gpu::Picture* both = stereo_.Compose(ctx, *frame);
        if (both) {
            frame = both;
            split = Stereo::Side();
        }
    }
    shown_ = split;
    screenshot::Shown(ctx, *frame);
    return frame == target ? nullptr : frame;
}
