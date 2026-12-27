#pragma once
#include <array>
#include <cstdint>
#include <vector>

#include "gpu/render_hooks.h"

// How the picture looks: the scene's glow, edges smoothed the cheap way, and the colours (F10, PICTURE).
class Look {
public:
    // the renderer dropped every picture
    void Reset() { *this = Look{}; }
    // the scene's bright parts blurred and added to it inside where, level 1 or 2
    void Bloom(gpu::RenderContext& ctx, gpu::TargetBase& scene, uint32_t level,
               const std::vector<std::array<int32_t, 4>>& where);
    // the frame with its edges smoothed; null when it can't
    gpu::Picture* Fxaa(gpu::RenderContext& ctx, gpu::Picture& in);
    // the frame sharpened, level 1 or 2; null when it can't
    gpu::Picture* Sharpen(gpu::RenderContext& ctx, gpu::Picture& in, uint32_t level);
    static bool Original();  // the colours are
    // the frame with the player's colours; null when they are the original's, or it can't
    gpu::Picture* Colours(gpu::RenderContext& ctx, gpu::Picture& in);

private:
    gpu::Picture* small_[2] = {};
    gpu::Picture* smoothed_ = nullptr;
    gpu::Picture* sharp_ = nullptr;
    gpu::Picture* coloured_ = nullptr;
    bool bloom_failed_ = false, fxaa_failed_ = false, sharpen_failed_ = false, colours_failed_ = false;  // not tried again until a restart
};
