#pragma once
#include "gpu/render_hooks.h"

// Stereoscopic 3D (F10, DISPLAY): the scene is drawn once for each eye (RenderHooks::Eyes), and the two pictures are
// put together here the way the player's display or glasses want them.
class Stereo {
public:
    static bool On();
    // half of how far apart the eyes' pictures of the furthest things are, of the picture's width
    static float Depth();
    // where the screen is, of the distance to who is in the middle of the picture
    static float Plane();

    // the renderer dropped every picture
    void Reset() { *this = Stereo{}; }
    void KeepLeft(gpu::RenderContext& ctx, gpu::Picture& left);
    // side by side in one picture, for the window's halves; else null, or red and cyan
    static gpu::RenderHooks::Split Side();
    // null when it can't
    gpu::Picture* Compose(gpu::RenderContext& ctx, gpu::Picture& right);

private:
    gpu::Picture* Fitting(gpu::RenderContext& ctx, gpu::Picture*& p, const gpu::Picture& like);
    gpu::Picture *left_ = nullptr, *out_ = nullptr;
    bool failed_ = false;
};
