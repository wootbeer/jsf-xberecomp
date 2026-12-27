#pragma once
#include <cstdint>

#include "gpu/render_hooks.h"

// SMAA 1x (third_party/smaa) over the finished frame: edges, blending weights, then the blend.
class Smaa {
public:
    // the renderer dropped every picture
    void Reset();
    // in with its edges smoothed, at quality 1 (low) to 4 (ultra); null when it can't
    gpu::Picture* Apply(gpu::RenderContext& ctx, gpu::Picture& in, uint32_t quality);

private:
    bool MakePictures(gpu::RenderContext& ctx, const gpu::Picture& in);

    gpu::Picture* area_ = nullptr;
    gpu::Picture* search_ = nullptr;
    gpu::Picture* edges_ = nullptr;
    gpu::Picture* weights_ = nullptr;
    gpu::Picture* out_ = nullptr;
    uint32_t failed_ = 0;  // the quality that failed, not tried again until the renderer restarts
};
