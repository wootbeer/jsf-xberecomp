#pragma once
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "gpu/shaders.h"
#include "gpu/state.h"
#include "gpu/vertex.h"

// Frame interpolation: pictures between the game's own, for displays faster than its 60 frames a second. The game runs
// as it does without. gpu::RenderHooks (ReplayRate) has the last whole frame drawn again for each picture; here its 3D
// and HUD draws are put between where they were a frame before and where they are. The screen is up to a frame later.
namespace interpolation {

using Matrix = std::array<double, 16>;  // for column vectors
Matrix Mul(const Matrix& a, const Matrix& b);
bool Inverse(const Matrix& m, Matrix& out);

// the horizontal scale of the viewport constants a vertex program ends with, where its wide view is (widescreen.cpp)
float Narrowed(const gpu::State& s);

// State::note's first word, from the title's thread: what a draw is of
enum Part : uint32_t {
    kOther,
    kScene,   // the 3D before the HUD, in perspective
    kMarker,  // a HUD piece over a target in the 3D
};

// a scene draw's camera, as this picture is seen: clip = seen * world, the wide view's shape in it
struct Sight {
    Matrix seen;
    Matrix step;  // a step of the game before, for a replay with one
    bool stepped = false;
    std::array<float, 3> eye, forward;
};

// all of it on the render thread
class Interpolator {
public:
    float Rate();  // RenderHooks::ReplayRate
    void NumberDraw(uint32_t n);
    // Kept frames: remembers the draw. Replays: gives it its vertices back, false when it had none
    bool Geometry(const gpu::State& s, gpu::Assembled& a);
    void Constants(float (*vsc)[4], gpu::DrawConstants& c);
    void EndDraw() { draw_ = -1; }
    bool FrameKept();
    void BeginReplay(float t, uint32_t eye);
    void EndReplay() { replaying_ = false; }
    bool Replaying() const { return replaying_; }
    uint32_t Eye() const { return replaying_ ? eye_ : 0; }  // 0 left, or the only one
    // between Geometry and Constants. False when depth can't be turned back into distances with it
    bool See(const gpu::State& s, Sight& out) const;
    // it is where it was in the world a frame before. Asked once for each of the title's draws in the scene
    bool Still(const gpu::State& s);
    // A replay draws into targets of its own, and samples those it has drawn. Depth the game samples, its shadow map, is
    // instead left as the kept frame had it: the next frame's goes to another copy. False for what needs no drawing again
    bool TargetKey(const gpu::Surface& s, bool depth, uint64_t& key);
    void Sample(uint32_t data, bool depth, uint64_t& key);

private:
    using Rows = std::array<float, 16>;     // clip = rows * (x, y, z, 1), as both kinds of vertex shader have them

    // a view and a projection. Fixed function ones have the viewport in them
    struct Camera {
        Matrix m, inverse;
        Matrix plain;  // without the viewport
        std::array<float, 3> forward;
        bool perspective, invertible;
        uint32_t draws = 0;
        int32_t before = -1;  // the same one in the frame before
    };
    // everything drawn with one matrix
    struct Object {
        Rows rows, before;
        Matrix world;  // where has_world
        bool program, has_world;
        bool moved = false;  // before is not rows
        int32_t camera;
        std::array<double, 3> velocity{};
    };
    struct Draw {
        gpu::Assembled geometry;  // no vectors; the pointers are into Frame::memory
        int8_t unit_texcoords = -1;  // Assembled's
        bool converted = false;
        bool program = false;
        bool still = false;
        uint32_t part = kOther;
        float narrowed = 1;  // by a program's end, after its rows
        int32_t object = -1;
    };
    struct Link {
        uint64_t key;  // what was drawn
        uint32_t object;
        auto operator<=>(const Link&) const = default;
    };
    class Memory {
    public:
        uint8_t* Keep(const void* p, size_t n);
        void Clear() { chunk_ = used_ = 0; }

    private:
        static constexpr size_t kChunk = 4u << 20;
        struct Chunk {
            std::unique_ptr<uint8_t[]> p;
            size_t size;
        };
        std::vector<Chunk> chunks_;
        size_t chunk_ = 0, used_ = 0;
    };
    struct Frame {
        uint64_t number = 0;
        std::vector<uint32_t> first;  // by the draw's number, into draws: one may be drawn in parts
        std::vector<Draw> draws;
        std::vector<Object> objects;
        std::vector<Camera> cameras;
        std::vector<Link> links;
        std::unordered_map<uint64_t, uint32_t> object_of, camera_of;
        Memory memory;
        void Clear();
    };

    // what a frame did with a shadow map, which the game draws every other frame only
    struct ShadowMap {
        uint64_t copy = 0;  // a bit of its key
        bool drawn = false, sampled = false;
        bool again = false;  // drawn once more after it was sampled: one copy can't hold both
    };
    ShadowMap& MapNow(uint32_t data);

    static void CopyLayout(const gpu::Assembled& from, gpu::Assembled& to);
    static uint64_t CameraKey(const gpu::State& s, bool program, std::array<float, 16>& port);
    int32_t FindCamera(const gpu::State& s, bool program);
    void MoveEye(const Draw& d, float* rows) const;
    void FindFocus();
    void AddObject(Draw& d, const Rows& rows);
    bool Pair(Frame& now, const Frame& last);

    Frame frames_[3];
    Frame* now_ = &frames_[0];    // under way
    Frame* kept_ = &frames_[1];   // the last whole one
    Frame* last_ = &frames_[2];   // the one before it
    uint64_t presents_ = 0;
    bool replaying_ = false;
    float t_ = 1;
    int64_t draw_ = -1;
    uint32_t next_ = 0, end_ = 0;
    // of the draw between Geometry and Constants
    uint64_t key_ = 0;
    int32_t camera_ = -1;
    Matrix world_{};
    Rows rows_{};
    bool blend_ = false;
    uint32_t part_ = kOther;
    // where the title's scene draws are in the world, in this frame and, by x, in the one before
    std::vector<std::array<float, 12>> places_, places_before_;
    // 3D
    uint32_t eye_ = 0;
    float focus_ = 0;  // how far what is about the middle is, eased
    std::chrono::steady_clock::time_point focused_{};
    std::unordered_set<uint64_t> drawn_;  // targets this replay drew into
    std::unordered_map<uint32_t, uint64_t> map_copy_;  // the depth ever sampled, by address, and its copy last drawn
    std::unordered_map<uint32_t, ShadowMap> maps_now_, maps_kept_;  // of the frame under way and the one before
    bool between_ = false;  // there are replays while the game draws
    uint32_t logged_ = 0;
};

}  // namespace interpolation
