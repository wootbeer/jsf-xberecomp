#pragma once
#include <array>
#include <cstdint>
#include <vector>

#include "common/interpolation.h"
#include "gpu/render_hooks.h"

// Modern effects on the 3D scene, before the HUD goes over it (F10; all off as the game starts): ambient occlusion,
// temporal smoothing and motion blur. All go by the depth buffer and the camera the game draws with, each inside its
// own player's view.
class Scene {
public:
    using Rect = std::array<int32_t, 4>;  // left, top, right, bottom

    // of a draw
    struct DrawInfo {
        bool scene = false;   // of the 3D before the HUD, seen in perspective
        bool still = false;   // hasn't moved in the world since the frame before
        bool replay = false;  // drawn again, between the title's frames
        interpolation::Sight sight{};
        std::array<float, 16> projection{};  // as Direct3D has it, with the wide view's shape
    };

    static bool Wanted();   // any of them on, or bloom, which asks where the scene is
    static bool Smooths();  // temporal smoothing is on, and can be
    static bool Marks();    // whether draws are still or not is asked
    void Reset() { *this = Scene{}; }
    // a frame starts, the title's or a replay. One of these can come in the middle of the title's
    void Begin(bool replay) { frames_[replay].Clear(); }
    // a draw's targets are bound; true when passes were run
    bool Bound(gpu::RenderContext& ctx, const gpu::State& s, gpu::TargetBase* rt, gpu::TargetBase* ds,
               const DrawInfo& d);
    // moves a draw's viewport by the part of a pixel this frame's samples are taken at
    void Shift(const DrawInfo& d, float (&view)[4]) const;
    // the 3D is done, or one player's: the target it is in, null without any, and where in it, in pixels
    gpu::TargetBase* Drawn(gpu::RenderContext& ctx, bool replay, std::vector<Rect>& where);

private:
    static constexpr size_t kParts = 2;  // each player's 3D may end with a HUD of their own

    struct View {
        uint32_t x = 0, y = 0, w = 0, h = 0;  // the console's pixels
        interpolation::Sight sight{};
        // half the width and height seen at distance 1, and depth / w = scale + offset / w
        float half_w = 1, half_h = 1, depth_scale = 1, depth_offset = -1;
        uint32_t draws = 0;

        bool SamePlace(const View& o) const { return x == o.x && y == o.y && w == o.w && h == o.h; }
        float Far() const;
    };
    // as the shaders have them
    struct Constants {
        float rect[4];
        float camera[4];
        float a[4];
    };
    // pictures kept from frame to frame
    struct Past {
        gpu::Picture* picture[2] = {};
        uint32_t newest = 0;
        std::vector<View> views;
    };

    static bool Cut(const View& a, const View& b);
    static const View* Same(const std::vector<View>& in, const View& v);
    static std::array<float, 16> Back(const View& v, const interpolation::Matrix& then);
    static Rect RectOf(const Constants& c);
    Constants Of(const View& v, uint32_t pw, uint32_t ph) const;
    template <class Target>
    bool Run(gpu::RenderContext& ctx, const char* ps, std::array<const gpu::Picture*, 4> in, const Constants& c,
             Target& out, gpu::PassBlend blend = gpu::PassBlend::None, bool whole = false);
    bool ClearMoving(gpu::RenderContext& ctx, uint32_t w, uint32_t h);
    bool EndMoved(gpu::RenderContext& ctx, gpu::TargetBase& ds);
    void Occlusion(gpu::RenderContext& ctx, gpu::TargetBase& rt, gpu::TargetBase& ds, const View& v);
    void Smooth(gpu::RenderContext& ctx, gpu::TargetBase& rt, gpu::TargetBase& ds, const std::vector<View>& views);
    void Motion(gpu::RenderContext& ctx, gpu::TargetBase& rt, gpu::TargetBase& ds, const View& v);

    float gw_ = 640, gh_ = 480;
    gpu::Surface rt_, zs_;  // the scene's
    bool replay_ = false;
    // the frame under way, apart for the title's and a replay
    struct Frame {
        std::vector<View> views;  // by camera
        bool moved = false;       // a run of draws that move is under way: whose view, and the depth before it
        View of;
        uint32_t runs = 0;
        gpu::Picture* before = nullptr;
        gpu::Picture* moving = nullptr;  // the depth of what moved, 0 elsewhere
        bool moving_clear = false;
        size_t parts = 0;

        void EndPart() {
            views.clear();
            moved = false;
            parts++;
        }
        void Clear() {
            EndPart();
            moving_clear = false;
            runs = 0;
            parts = 0;
        }
    };
    Frame frames_[2];
    Frame& Now() { return frames_[replay_]; }
    gpu::Picture* half_[2] = {};
    Past past_[2][kParts];          // of the title's frames and of those between them
    std::vector<View> last_[kParts];  // of the title's frame before
    uint32_t step_[2] = {};  // of the game's own frames, and of the pictures between: each goes round all the moves
    bool told_ = false, failed_ = false;  // failed: not tried again until a restart
};
