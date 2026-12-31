// Widescreen, drawn into the game's 4:3 frame: see widescreen.h. The design and the facts about the game are Jedi
// Starfighter Recomp's.
//
// - A 3D draw's projection (or, for a vertex program, the viewport constant it ends with) has its x scaled by k.
// - The HUD is fixed function 3D through an orthographic projection onto the screen's pixels, a piece's world
//   translation its place; menus are the same or pretransformed. Each piece is scaled by k toward an anchor, so it
//   keeps its shape: the middle, or a side of the screen. What is as wide as the screen is left to stretch.
// - A frame with no 3D (menus) or a movie is drawn and shown at 4:3.
// - The HUD's size and its place on the wide screen are one map of the screen's pixels for each piece.
// - Where the 3D ends and the HUD begins is the first screen-space draw after the 3D, for the scene's effects.
#include "common/widescreen.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "app/app.h"
#include "common/interpolation.h"
#include "common/options.h"
#include "common/picture.h"
#include "core/log.h"
#include "gpu/render_hooks.h"
#include "gpu/texture.h"
#include "gpu/vertex.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/d3d8.h"
#include "xdk/hle.h"

namespace widescreen {

namespace {

constexpr float k4by3 = 4.0f / 3.0f;
constexpr float k16by9 = 16.0f / 9.0f;
constexpr float k16by10 = 16.0f / 10.0f;
constexpr float k21by9 = 64.0f / 27.0f;
constexpr float k32by9 = 32.0f / 9.0f;

constexpr uint32_t kView = 2, kProjection = 3, kWorld = 256;  // State::transforms
constexpr uint32_t kViewportScale = 58, kViewportOffset = 59;  // State::vsc
constexpr uint32_t kBackBufferPointer = SYM(D3D_Device) + 0x207C;  // CDevice_BackBuffer in the 4361 layout

// d3d::Post's ids
constexpr uint32_t kPostMap = 1;         // of the pretransformed draws from here on: a Map
constexpr uint32_t kPostSceneDrawn = 2;  // the 3D is drawn, the HUD comes next

std::atomic<float> g_ratio{k4by3};  // of the setting
std::atomic<bool> g_static{true};   // a menu or a movie, 4:3; the game starts with its movies
std::atomic<bool> g_play{false};     // the last frame was of play

float SettingRatio() {
    auto shape = [](app::Mode m) {
        return m.width && m.height ? std::clamp(float(m.width) / float(m.height), k4by3, k32by9) : k4by3;
    };
    switch (g_options.aspect) {
        case k4x3: return k4by3;
        case k16x10: return k16by10;
        case k16x9: return k16by9;
        case k21x9: return k21by9;
        case k32x9: return k32by9;
        case kWindow: return shape(app::Shown());
        default: return shape(app::CachedOutput());
    }
}

bool Wide() { return g_ratio.load() > k4by3 + 0.01f; }

// whether the draws are looked at: something is done to them, or has to know of them
bool Active() {
    return Wide() || g_options.hud_size != 100 || g_options.hide_hud || g_options.stereo ||
           g_options.field_of_view != 100 || Scene::Wanted();
}

float ReadFloat(uint32_t va) {
    float f;
    std::memcpy(&f, kernel::HostPtr(va), 4);
    return f;
}

// Bounds on the screen, in the game's pixels
struct Box {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    void Add(float x, float y) {
        x0 = std::min(x0, x);
        y0 = std::min(y0, y);
        x1 = std::max(x1, x);
        y1 = std::max(y1, y);
    }
    float W() const { return x1 - x0; }
    float H() const { return y1 - y0; }
    float Cx() const { return (x0 + x1) / 2; }
    float Cy() const { return (y0 + y1) / 2; }
    bool Near(const Box& b, float d) const {
        return std::abs(x0 - b.x0) <= d && std::abs(y0 - b.y0) <= d && std::abs(x1 - b.x1) <= d &&
               std::abs(y1 - b.y1) <= d;
    }
};

// Target markers. Their pieces are told from the panels' by place: the game puts a marker's nodes where its target is
// every frame, and lays the panels' out once.
class Markers {
public:
    void NodePlaced(uint32_t node, float x, float y, float z) {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;
        std::lock_guard lock(m_);
        uint32_t h = node * 2654435761u >> 8;
        for (uint32_t i = 0; i < 16; i++) {
            Node& n = nodes_[(h + i) % kNodes];
            if (n.node == node) {
                if (n.x == x && n.y == y && n.z == z) return;
                // moving is twice within ten frames; a panel's piece is put once where it shows
                n.times = n.moved + 10 >= frame_ ? n.times + 1 : 1;
                n.moved = frame_;
                n.x = x;
                n.y = y;
                n.z = z;
                if (n.times >= 2 && moves_.size() < 4096) moves_.push_back({x, y, frame_});
                return;
            }
            if (!n.node || n.moved + 600 < frame_) {
                n = {node, x, y, z, 0, 0};
                return;
            }
        }
    }

    // the marker's nodes: the arrow +0x80 and the bracket +0x84 with all their models' parts, and the others from +0x78
    // to +0x98. The arcs +0x88 to +0x94 are widgets, with their node at +0x64
    void MarkerSeen(uint32_t marker) {
        std::lock_guard lock(m_);
        for (uint32_t o = 0x78; o <= 0x98; o += 4) {
            uint32_t w = kernel::R32(marker + o);
            if (!Pointer(w)) continue;
            Seen(widgets_, w);
            if (o >= 0x88 && o <= 0x94 && mem::IsCommitted(w + 0x67)) w = kernel::R32(w + 0x64);
            // the arcs +0x90 and +0x94 are around the arrow, +0x88 and +0x8C around the bracket
            if (o >= 0x80 && o <= 0x94) SeeParts(w, o >= 0x90 ? kernel::R32(marker + 0x80) : w, 0);
        }
        uint32_t bracket = kernel::R32(marker + 0x84);
        if (Pointer(bracket)) Seen(brackets_, bracket);
    }

    void ArrowSeen(uint32_t node) {
        std::lock_guard lock(m_);
        Seen(arrows_, node);
    }

    bool NearBracket(float x, float y, float r) {
        std::lock_guard lock(m_);
        return std::any_of(brackets_.begin(), brackets_.end(), [&](const Widget& w) {
            return Readable(w.node) &&
                   std::hypot(ReadFloat(w.node + kPlace) - x, ReadFloat(w.node + kPlace + 4) - y) <= r + 64;
        });
    }

    void EndFrame() {
        std::lock_guard lock(m_);
        frame_++;
        auto old = [&](const auto& e) { return e.frame + kKeep < frame_; };
        std::erase_if(moves_, old);
        std::erase_if(widgets_, old);
        std::erase_if(arrows_, old);
        std::erase_if(brackets_, old);
        std::erase_if(parts_, old);
    }

    // a HUD piece's world translation is its place: x and z are the screen's x and y, y its layer. An arrow's x comes
    // with it when the piece is one of an arrow's
    bool IsMarker(float x, float layer, float y, std::optional<float>& arrow) {
        std::lock_guard lock(m_);
        auto same = [&](float nx, float ny) { return std::abs(nx - x) < 0.01f && std::abs(ny - y) < 0.01f; };
        // a model's part is beside its node's place, at its own in the world
        bool part = false;
        for (const Part& p : parts_) {
            if (!Readable(p.node) || !same(ReadFloat(p.node + kWorldPlace), ReadFloat(p.node + kWorldPlace + 4)) ||
                std::abs(ReadFloat(p.node + kWorldPlace + 8) - layer) > 0.5f)
                continue;
            part = true;
            bool shown = std::any_of(arrows_.begin(), arrows_.end(), [&](const Widget& w) { return w.node == p.of; });
            if (!shown || !Readable(p.of)) continue;
            arrow = ReadFloat(p.of + kPlace);
            return true;
        }
        bool marker = part || std::any_of(moves_.begin(), moves_.end(), [&](const Move& m) { return same(m.x, m.y); }) ||
                      std::any_of(widgets_.begin(), widgets_.end(), [&](const Widget& w) {
                          return Readable(w.node) && same(ReadFloat(w.node + kPlace), ReadFloat(w.node + kPlace + 4));
                      });
        if (!marker) return false;
        // what is around a bracket has its very place, as what is around an arrow has the arrow's: a target half off the
        // screen has both, side by side
        auto at = [&](const std::vector<Widget>& in) {
            return std::any_of(in.begin(), in.end(), [&](const Widget& w) {
                return Readable(w.node) && same(ReadFloat(w.node + kPlace), ReadFloat(w.node + kPlace + 4));
            });
        };
        if (at(brackets_) && !at(arrows_)) return true;
        // the arcs and the triangle drawn with an arrow are around it on its layer; the bracket's is far above
        for (const Widget& w : arrows_) {
            if (!Readable(w.node)) continue;
            float ax = ReadFloat(w.node + kPlace);
            if (std::hypot(ax - x, ReadFloat(w.node + kPlace + 4) - y) <= 60 &&
                std::abs(ReadFloat(w.node + kPlace + 8) - layer) <= 300) {
                arrow = ax;
                break;
            }
        }
        return true;
    }

private:
    static constexpr uint32_t kNodes = 8192;
    static constexpr uint32_t kPlace = 0x78;       // a node's x, y, z, within its parent
    static constexpr uint32_t kWorldPlace = 0x38;  // the same in the world: the HUD's camera is not turned
    static constexpr uint32_t kChildren = 0x14;    // a vector's address, its first two words the begin and the end
    static constexpr uint64_t kKeep = 3;      // frames

    struct Node {
        uint32_t node;
        float x, y, z;
        uint64_t moved;
        uint32_t times;
    };
    struct Move {
        float x, y;
        uint64_t frame;
    };
    struct Widget {
        uint32_t node;
        uint64_t frame;
    };

    struct Part {
        uint32_t node, of;  // of: the marker's node it is part of
        uint64_t frame;
    };

    static bool Pointer(uint32_t p) { return p >= 0x00010000u && p < 0x08000000u && !(p & 3); }

    // a node and those below it
    void SeeParts(uint32_t node, uint32_t of, int depth) {
        if (!Pointer(node) || !Readable(node) || depth > 4 || parts_.size() >= 4096) return;
        auto p = std::find_if(parts_.begin(), parts_.end(), [&](const Part& e) { return e.node == node; });
        if (p != parts_.end()) *p = {node, of, frame_};
        else parts_.push_back({node, of, frame_});
        uint32_t list = kernel::R32(node + kChildren);
        if (!Pointer(list) || !mem::IsCommitted(list) || !mem::IsCommitted(list + 7)) return;
        uint32_t at = kernel::R32(list), end = kernel::R32(list + 4);
        if (!Pointer(at) || end < at || end - at > 64 * 4) return;
        for (; at < end && mem::IsCommitted(at); at += 4) SeeParts(kernel::R32(at), of, depth + 1);
    }

    // freed since it was seen, its memory may be gone
    static bool Readable(uint32_t node) {
        return mem::IsCommitted(node) && mem::IsCommitted(node + kPlace + 11);
    }

    void Seen(std::vector<Widget>& in, uint32_t node) {
        for (Widget& w : in) {
            if (w.node != node) continue;
            w.frame = frame_;
            return;
        }
        in.push_back({node, frame_});
    }

    std::mutex m_;
    uint64_t frame_ = 1;
    std::vector<Node> nodes_ = std::vector<Node>(kNodes);
    std::vector<Move> moves_;
    std::vector<Widget> widgets_, arrows_, brackets_;
    std::vector<Part> parts_;
};
Markers g_markers;

// where a screen-space draw goes, in the game's pixels
struct Map {
    float sx = 1, tx = 0, sy = 1, ty = 0;
    bool operator==(const Map&) const = default;
};

// HUD pieces and the sides they were put against, this frame's and the last's
class Pieces {
public:
    struct Piece {
        Box box;
        float anchor;
    };
    void Add(const Box& b, float anchor) {
        for (const Piece& p : now_)
            if (p.box.Near(b, 0)) return;
        if (now_.size() < 256) now_.push_back({b, anchor});
    }
    void Flip() {
        last_.swap(now_);
        now_.clear();
    }
    void Clear() { now_.clear(); }
    template <typename F>
    const Piece* Find(F f) const {
        for (const auto* v : {&now_, &last_})
            for (const Piece& p : *v)
                if (f(p)) return &p;
        return nullptr;
    }
    const std::vector<Piece>& Last() const { return last_; }

private:
    std::vector<Piece> now_, last_;
};

class Hooks final : public gpu::RenderHooks {
public:
    // title thread

    void TitleCall(uint32_t /*prim*/, uint32_t start, uint32_t count, const uint8_t* indices) override {
        start_ = start;
        count_ = count;
        indices_ = indices;
    }

    bool TitleDraw(gpu::State& s, std::vector<uint32_t>* vertices, uint32_t stride) override {
        changed_ = false;
        s.note[0] = interpolation::kOther;
        if (!Active()) {
            Pretransformed({});
            return true;
        }
        program_ = (s.vs_handle & 1) && s.vs && !s.vs->program.empty();
        pre_ = !(s.vs_handle & 1) && (s.vs_handle & 0xE) == 0x4;
        const float* proj = s.transforms[kProjection].data();
        on_screen_ = OnScreen(s);
        ortho_ = on_screen_ && !program_ && !pre_ && proj[11] == 0 && proj[15] != 0;
        flat_ = on_screen_ && (pre_ || ortho_);
        uint32_t w = 640, h = 480;
        gpu::SurfaceSize(s.rt, w, h);
        w_ = float(w);
        h_ = float(h);
        box_.reset();
        colour_ = 0xFFFFFFFF;
        if (flat_) Measure(s, vertices, stride);
        Count(s, vertices != nullptr);
        // a screen that opens over play is drawn after its own panel: from there on by its rules, not from the next
        // frame, or its buttons would be put with the corner panels they are over for one frame
        if (flat_ && kind_ == Kind::Play && flat_draws_ >= 4 && scene_draws_ && Covered() >= 0.5f) kind_ = Kind::Over;
        if (g_static) {
            Pretransformed({});
            return true;
        }
        if (flat_) EndScene();
        k_ = Squeeze();
        // the shadow map, drawn from the sun: a colour target with no memory. Not a view of the screen, and the game
        // looks it up where it was drawn
        if (s.rt.header && !s.rt.data) return true;
        marker_ = false;
        arrow_.reset();
        if (pre_) {
            Map m;
            if (on_screen_ && Flat(s, m)) return false;
            Pretransformed(m);
        } else if (Inset(s)) {
            if (Hides()) return false;
            MoveViewport(s);
        } else if (ortho_) {
            const float* place = &s.transforms[kWorld][12];
            marker_ = g_markers.IsMarker(place[0], place[1], place[2], arrow_);
            if (marker_) s.note[0] = interpolation::kMarker;
            NoteFrame();
            Map m;
            if (Flat(s, m)) return false;
            if (m != Map{}) ScaleProjection(s, Ndc(m));
        } else if (program_ || proj[11] != 0) {
            Map to{k_, 0, 1, 0};  // in the view's own space, -1 to 1
            bool hud = Centre(s, to) || (on_screen_ && !program_ && InsideFrame(s, to));
            if (hud && Hides()) return false;
            if (!hud) NoteScene(s);
            if (program_) ScaleProgram(s, to);
            else ScaleProjection(s, to);
        }
        return true;
    }

    void TitleDrawn(gpu::State& s) override {
        if (!changed_) return;
        s.transforms[kProjection] = projection_;
        s.viewport = viewport_;
        s.vsc[kViewportScale] = scale_;
        s.vsc[kViewportOffset] = offset_;
        changed_ = false;
    }

    // the 3D before the HUD is all drawn, if there was any since the last time: each player's view may have its own HUD
    void EndScene() {
        uint32_t draws = 0;
        for (const PlayersView& v : views_)
            if (!v.done) draws += v.draws;
        if (draws < 4) return;
        for (PlayersView& v : views_) v.done = true;
        ends_++;
        d3d::Post(kPostSceneDrawn, nullptr, 0);
    }

    // of the last frame, once EndFrame looked at it
    bool Playing() const { return looked_ && kind_ == Kind::Play && !Menu(); }

    // after a Swap: what the next frame is, from the one that ended
    void EndFrame() {
        bool counted = looked_;  // else the frame was not looked at: just started, or the setting changed
        g_ratio = SettingRatio();
        backdrop_run_ = backdrop_ ? backdrop_run_ + 1 : 0;
        float covered = Covered();
        // over play: in at half the screen covered, out below a third. Play's HUD covers about a fifth
        Kind now = counted ? Kind::Play : kind_;
        if (counted) {
            if (movie_ && !scene_draws_) now = Kind::Static;
            else if (flat_draws_ < 4 && !(kind_ == Kind::Over && covered >= 0.33f)) now = Kind::Play;
            else if (!scene_draws_) now = Kind::Static;
            else if (covered >= (kind_ == Kind::Over ? 0.33f : 0.5f)) now = Kind::Over;
        }
        if (now != logged_kind_ && logged_ < 40) {
            static const char* const kNames[] = {"play", "a screen over play", "a menu or movie, 4:3"};
            logged_++;
            logged_kind_ = now;
            LOGI("widescreen: %s (%u 3D draws, %u flat ones over %.0f%% of the screen, the 3D ended %u times, %u "
                 "draws after)",
                 kNames[int(now)], scene_draws_, flat_draws_, 100 * covered, ends_, late_draws_);
        }
        // the sides play's pieces were on, kept while something is over play
        if (kind_ == Kind::Play && now == Kind::Play) play_.Flip();
        else play_.Clear();
        kind_ = now;
        g_static = now == Kind::Static;
        panels_.Flip();
        frames_.clear();
        cover_.reset();
        last_flat_draws_ = flat_draws_;
        scene_draws_ = flat_draws_ = ends_ = late_draws_ = 0;
        views_.clear();
        looked_ = Active();
        movie_ = backdrop_ = false;
    }

    // render thread

    void Reset(gpu::RenderContext&) override { picture_.Reset(); }

    void Command(gpu::RenderContext& ctx, const gpu::State& s, uint32_t id, const float* p, uint32_t n) override {
        if (id == gpu::kCommandEyeDrawn) picture_.LeftDrawn(ctx, ctx.FindTarget(s.rt, false));
        else if (id == kPostSceneDrawn) picture_.SceneDrawn(ctx, between_.Replaying());
        // a replay's draws come back as they were drawn, and the title's own may be half done
        else if (id == kPostMap && n == 4 && !between_.Replaying()) pre_map_ = {p[0], p[1], p[2], p[3]};
    }

    bool Bound(gpu::RenderContext& ctx, const gpu::State& s, gpu::TargetBase* rt, gpu::TargetBase* ds, bool) override {
        return picture_.Bound(ctx, s, rt, ds, between_);
    }
    void Viewport(const gpu::State&, const gpu::TargetBase&, float view[4], tagRECT&) override {
        picture_.Viewport(*reinterpret_cast<float(*)[4]>(view));
    }
    gpu::Picture* Frame(gpu::RenderContext& ctx, gpu::TargetBase& t) override {
        return picture_.Frame(ctx, t, between_.Eye());
    }
    Split Shown() const override { return picture_.Shown(); }
    uint32_t Eyes() override { return Stereo::On() ? 2 : 1; }

    // pretransformed vertices, whose x and y are the screen's
    bool Geometry(const gpu::State& s, gpu::Assembled& a) override {
        // a draw made again comes back as it was drawn
        if (!between_.Replaying()) Move(a);
        return between_.Geometry(s, a);
    }

    // frame interpolation; there is one RenderHooks for all
    float ReplayRate() override {
        picture_.Begin(false);
        return between_.Rate();
    }
    void KeepDraw(uint32_t n, const gpu::State&) override { between_.NumberDraw(n); }
    void DrawKept() override { between_.EndDraw(); }
    void ReplayDraw(uint32_t n, gpu::State&) override { between_.NumberDraw(n); }
    void DrawReplayed(gpu::State&) override { between_.EndDraw(); }
    void Constants(float (*vsc)[4], gpu::DrawConstants& c, const gpu::TargetBase*, uint32_t) override {
        between_.Constants(vsc, c);
    }
    bool FrameKept(const gpu::Surface&) override { return between_.FrameKept(); }
    void BeginReplay(float t, uint32_t eye) override {
        picture_.Begin(true);
        between_.BeginReplay(t, eye);
    }
    void EndReplay() override { between_.EndReplay(); }
    bool TargetKey(const gpu::Surface& s, bool depth, uint64_t& key) override {
        between_.TargetKey(s, depth, key);
        return true;
    }
    void Sample(uint32_t data, bool depth, int, uint64_t& key, float&, bool&) override {
        between_.Sample(data, depth, key);
    }

private:
    void Move(gpu::Assembled& a) {
        if (!a.pretransformed || pre_map_ == Map{} || !(a.regs & 1)) return;
        auto move = [&](uint8_t* x) {
            float at[2];
            std::memcpy(at, x, sizeof(at));
            at[0] = at[0] * pre_map_.sx + pre_map_.tx;
            at[1] = at[1] * pre_map_.sy + pre_map_.ty;
            std::memcpy(x, at, sizeof(at));
        };
        if (!a.vertices.empty()) {  // four floats a register, the position's first
            size_t size = a.vertices.size() / a.vertex_count;
            for (size_t v = 0; v < a.vertex_count; v++) move(reinterpret_cast<uint8_t*>(&a.vertices[v * size]));
            return;
        }
        const gpu::VertexElement& e = a.elements[0];
        gpu::VertexBuffer& vb = a.buffers[e.buffer];
        if (!vb.src || !vb.stride) return;
        moved_.assign(vb.src, vb.src + vb.bytes);
        for (size_t at = e.offset; at + 8 <= moved_.size(); at += vb.stride) move(&moved_[at]);
        vb.src = moved_.data();
    }

    enum class Kind { Play, Over, Static };
    static constexpr uint32_t kColumns = 32, kLines = 24;

    static bool OnScreen(const gpu::State& s) {
        uint32_t back = kernel::R32(kBackBufferPointer);
        return s.rt.data && back && (s.rt.header == back || s.rt.data == kernel::R32(back + 4));
    }

    // the render thread's map for the pretransformed draws that follow
    void Pretransformed(const Map& m) {
        if (m == posted_) return;
        posted_ = m;
        float p[4] = {m.sx, m.tx, m.sy, m.ty};
        d3d::Post(kPostMap, p, 4);
    }

    // the bounds of a flat draw's vertices, and its first vertex's colour
    void Measure(const gpu::State& s, const std::vector<uint32_t>* given, uint32_t given_stride) {
        constexpr uint32_t kMost = 4096;
        if (!count_ || count_ > kMost) return;
        const gpu::VertexShader* layout = s.vs.get();
        if (!(s.vs_handle & 1)) {
            if (s.vs_handle != fvf_) gpu::FvfInputs(fvf_ = s.vs_handle, fvf_layout_);
            layout = &fvf_layout_;
        }
        if (!layout) return;
        uint32_t lo = start_, hi = start_ + count_ - 1;
        if (indices_) {
            lo = 0xFFFF;
            hi = 0;
            for (uint32_t i = 0; i < count_; i++) {
                uint16_t v;
                std::memcpy(&v, indices_ + i * 2, 2);
                lo = std::min<uint32_t>(lo, v);
                hi = std::max<uint32_t>(hi, v);
            }
            if (!given) {
                lo += s.base_vertex;
                hi += s.base_vertex;
            }
        }
        if (hi - lo >= kMost) return;
        // a register's data in the first vertex; null when it has none
        auto find = [&](int reg, uint32_t bytes, uint32_t& stride) -> const uint8_t* {
            const auto& in = layout->inputs[size_t(reg)];
            if (in.stream < 0) return nullptr;
            if (given) {
                stride = given_stride;
                if (in.stream || uint64_t(hi) * stride + in.offset + bytes > given->size() * 4) return nullptr;
                return reinterpret_cast<const uint8_t*>(given->data()) + size_t(lo) * stride + in.offset;
            }
            const auto& st = s.streams[size_t(in.stream)];
            if (!st.vb) return nullptr;
            stride = st.stride ? st.stride : layout->stream_stride[size_t(in.stream)];
            uint32_t va = mem::VirtualFromPhysical(kernel::R32(st.vb + 4)) + st.offset + lo * stride + in.offset;
            uint32_t end = va + (hi - lo) * stride + bytes - 1;
            for (uint64_t p = va & ~(mem::kPage - 1); p <= end; p += mem::kPage)
                if (!mem::IsCommitted(uint32_t(p))) return nullptr;
            return end < va ? nullptr : static_cast<const uint8_t*>(kernel::HostPtr(va));
        };
        constexpr uint32_t kFloat3 = 0x32, kFloat4 = 0x42, kColour = 0x40;
        uint32_t stride = 0, type = layout->inputs[0].type;
        if (type != kFloat3 && type != kFloat4) return;
        const uint8_t* p = find(0, type == kFloat3 ? 12 : 16, stride);
        if (!p) return;
        float wvp[16];
        if (!pre_) {
            float wv[16];
            Multiply(s.transforms[kWorld].data(), s.transforms[kView].data(), wv);
            Multiply(wv, s.transforms[kProjection].data(), wvp);
        }
        Box b;
        for (uint32_t v = lo; v <= hi; v++, p += stride) {
            float in[3];
            std::memcpy(in, p, sizeof(in));
            if (pre_) {
                b.Add(in[0], in[1]);
                continue;
            }
            float c[4];
            for (int i = 0; i < 4; i++) c[i] = in[0] * wvp[i] + in[1] * wvp[4 + i] + in[2] * wvp[8 + i] + wvp[12 + i];
            if (c[3] == 0) return;
            b.Add((c[0] / c[3] + 1) / 2 * w_, (1 - c[1] / c[3]) / 2 * h_);
        }
        box_ = b;
        vertices_ = hi - lo + 1;
        if (layout->inputs[3].type == kColour) {
            if (const uint8_t* c = find(3, 4, stride)) std::memcpy(&colour_, c, 4);
        }
    }

    static void Multiply(const float* a, const float* b, float* out) {
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++) {
                out[r * 4 + c] = 0;
                for (int i = 0; i < 4; i++) out[r * 4 + c] += a[r * 4 + i] * b[i * 4 + c];
            }
    }

    // what the frame is made of, for EndFrame
    void Count(const gpu::State& s, bool given) {
        if (!on_screen_) return;
        if (!flat_) {
            if (s.rs[gpu::kRsZEnable]) scene_draws_++;  // the menus' own pieces have no depth test
            return;
        }
        flat_draws_++;
        if (!box_) return;
        // Bink alone gives its vertices in the call
        if (given && pre_ && FullWidth()) movie_ = true;
        // a fade at rest covers nothing, nor does a star field that spans the screen
        bool clear = !s.textures[0] && (colour_ >> 24) < 0x20;
        if (clear || vertices_ > 32) return;
        for (uint32_t r = 0; r < kLines; r++) {
            float y = (float(r) + 0.5f) * h_ / kLines;
            if (y < box_->y0 || y > box_->y1) continue;
            for (uint32_t c = 0; c < kColumns; c++) {
                float x = (float(c) + 0.5f) * w_ / kColumns;
                if (x >= box_->x0 && x <= box_->x1) cover_.set(r * kColumns + c);
            }
        }
    }

    float Covered() const { return float(cover_.count()) / float(cover_.size()); }

    bool FullWidth() const { return box_->x0 <= 0.5f && box_->x1 >= w_ - 1.5f; }

    // a menu's backdrop has been up for some frames: Edges then moves nothing
    bool Menu() const { return backdrop_run_ >= 4; }

    // where a screen-space draw goes; true when it is of a HUD that is hidden
    bool Flat(const gpu::State& s, Map& m) {
        if (!box_) return false;
        if (FullWidth()) {
            bool dark = !(colour_ & 0x00C0C0C0) && (colour_ >> 24) >= 0x20;
            if (box_->y0 <= 0.5f && box_->y1 >= h_ - 1.5f && (s.textures[0] || dark)) backdrop_ = true;
            // over play a panel as wide as the screen goes with the rest; a plain veil or fade covers all of it
            if (kind_ == Kind::Over && s.textures[0]) m = Middle();
            return false;
        }
        m = Placed(*box_, PieceAnchor(*box_, true));
        return Hides();
    }

    // The HUD is hidden in play. With a few flat draws alone they are a scene's words
    bool Hides() const { return g_options.hide_hud && kind_ == Kind::Play && !Menu() && last_flat_draws_ >= 4; }

    // narrowed about the middle
    Map Middle() const { return {k_, w_ / 2 * (1 - k_), 1, 0}; }

    // narrowed toward an anchor, then made as large as the player has it: a corner panel about its corner, the rest
    // about the top, the middle or the foot of the screen. A target's marker keeps its size, or it would leave its target
    Map Placed(const Box& b, float a) {
        Map m{k_, (a + 1) / 2 * w_ * (1 - k_), 1, 0};
        float size = float(std::clamp(g_options.hud_size, 50u, 150u)) / 100;
        if (size == 1 || marker_ || kind_ != Kind::Play || Menu()) return m;
        float side = CornerSide(b);
        float x = (side + 1) / 2 * w_ * m.sx + m.tx;
        float y = side != 0 || b.Cy() > 0.75f * h_ ? h_ : b.Cy() < 0.3f * h_ ? 0 : h_ / 2;
        return {m.sx * size, m.tx * size + x * (1 - size), size, y * (1 - size)};
    }

    // the same in a view's space, -1 to 1 and up, for one as large as the screen
    Map Ndc(const Map& m) const { return {m.sx, m.sx - 1 + 2 * m.tx / w_, m.sy, 1 - m.sy - 2 * m.ty / h_}; }

    // where a piece goes: play's rules, or over play the middle, but for the pieces play had against a side
    float PieceAnchor(const Box& b, bool record) {
        if (kind_ == Kind::Over) {
            // play may go on below what is over it, the controller's picture for one: a marker has moved since
            if (marker_) return Anchor(b);
            for (const auto& p : play_.Last())
                if (p.box.Near(b, 2)) return p.anchor;
            return LabelOver(b);
        }
        float a = Anchor(b);
        if (record && a != 0) play_.Add(b, a);
        return a;
    }

    // -1 the left side, 0 the middle, 1 the right
    float Anchor(const Box& b) {
        if (marker_) {
            // with the 3D it marks; an arrow by a side of the 4:3 picture against the wide one's, else where its x is
            if (!arrow_) return 0;
            return *arrow_ < 0.15f * w_ ? -1.0f : *arrow_ > 0.85f * w_ ? 1.0f : 2 * *arrow_ / w_ - 1;
        }
        return g_options.hud_edges ? CornerSide(b) : 0;
    }

    // the corner panels are in the bottom part, below the crosshair. The top keeps the game's layout
    float CornerSide(const Box& b) {
        if (Menu() || b.Cy() < 0.58f * h_) return 0;
        if (b.x0 < w_ / 3 && b.x1 <= w_ * 2 / 3) return SidePiece(b, -1);
        if (b.x1 > w_ * 2 / 3 && b.x0 >= w_ / 3) return SidePiece(b, 1);
        return 0;
    }

    // a panel goes to its side, and what is in it
    float SidePiece(const Box& b, float side) {
        if (b.W() >= 90 && b.H() >= 90) {
            panels_.Add(b, side);
            return side;
        }
        auto label = [&](const Pieces::Piece& p) { return p.anchor == side && Labels(b, p.box); };
        return InPanel(b, side) || panels_.Find(label) ? side : 0;
    }

    // a line of text right above a panel, as the target's name is above its display. It may start well beside it
    static bool Labels(const Box& b, const Box& panel) {
        return b.H() < 40 && b.Cy() < panel.y0 && b.y1 > panel.y0 - 36 && b.x0 <= panel.Cx() && b.x1 >= panel.Cx();
    }

    // with something over play: the side of a label whose words changed since, where play had one
    float LabelOver(const Box& b) const {
        for (const auto& p : play_.Last()) {
            if (p.box.W() < 90 || p.box.H() < 90 || !Labels(b, p.box)) continue;
            for (const auto& l : play_.Last())
                if (l.anchor == p.anchor && Labels(l.box, p.box) && std::abs(l.box.y1 - b.y1) <= 6) return p.anchor;
        }
        return 0;
    }

    bool InPanel(const Box& b, float side) const {
        return panels_.Find([&](const Pieces::Piece& p) {
            return p.anchor == side && b.Cx() >= p.box.x0 - 8 && b.Cx() <= p.box.x1 + 8 && b.Cy() >= p.box.y0 - 8 &&
                   b.Cy() <= p.box.y1 + 8;
        });
    }

    float PanelOr(const Box& b, float other) const {
        if (!g_options.hud_edges) return other;
        return InPanel(b, -1) ? -1.0f : InPanel(b, 1) ? 1.0f : other;
    }

    // A HUD piece that 3D may be drawn in, as the target display's ring has its ship. Not a target's marker: one that
    // passes over the ring's place in the 4:3 picture took the ship with it
    void NoteFrame() {
        if (marker_ || !box_ || frames_.size() >= 64 || FullWidth() || box_->W() < 16 || box_->H() < 16) return;
        frames_.push_back({*box_, Placed(*box_, PanelOr(*box_, PieceAnchor(*box_, false)))});
    }

    // 3D whose origin is in one goes where it went
    bool InsideFrame(const gpu::State& s, Map& to) const {
        if (frames_.empty()) return false;
        float wv[16], wvp[16];
        Multiply(s.transforms[kWorld].data(), s.transforms[kView].data(), wv);
        Multiply(wv, s.transforms[kProjection].data(), wvp);
        if (wvp[15] <= 0) return false;
        float x = (wvp[12] / wvp[15] + 1) / 2 * w_, y = (1 - wvp[13] / wvp[15]) / 2 * h_;
        for (auto f = frames_.rbegin(); f != frames_.rend(); ++f) {
            if (x < f->box.x0 || x > f->box.x1 || y < f->box.y0 || y > f->box.y1) continue;
            to = Ndc(f->map);
            return true;
        }
        return false;
    }

    // a projection centred elsewhere on the screen goes by the HUD's rules, any other about the middle
    bool Centre(const gpu::State& s, Map& to) {
        const float* m = s.transforms[kProjection].data();
        if (!on_screen_ || m[11] == 0 || m[15] != 0 || std::abs(m[8] / m[11]) <= 0.05f) return false;
        float x = (m[8] / m[11] + 1) / 2 * w_, y = (1 - m[9] / m[11]) / 2 * h_;
        Box b{x - 4, y - 4, x + 4, y + 4};
        to = Ndc(Placed(b, Anchor(b)));
        return true;
    }

    // a viewport smaller than the screen: 3D inside the HUD. Half the screen is a player's of two
    bool Inset(const gpu::State& s) const {
        if (!on_screen_ || !s.viewport.w || !s.viewport.h) return false;
        float w = float(s.viewport.w) / w_, h = float(s.viewport.h) / h_;
        return !(w >= 0.9f && h >= 0.4f) && !(h >= 0.9f && w >= 0.4f);
    }

    // a draw of a player's view of the 3D, or after its end one the HUD's rules did not know
    void NoteScene(gpu::State& s) {
        const gpu::Viewport& v = s.viewport;
        if (!on_screen_ || kind_ == Kind::Static) return;
        auto at = std::find_if(views_.begin(), views_.end(), [&](const PlayersView& p) {
            return p.x == v.x && p.y == v.y && p.w == v.w && p.h == v.h;
        });
        if (at == views_.end()) at = views_.insert(views_.end(), {v.x, v.y, v.w, v.h, 0, false});
        if (at->done) {
            late_draws_++;
            return;
        }
        at->draws++;
        s.note[0] = interpolation::kScene;
    }

    void Keep(const gpu::State& s) {
        projection_ = s.transforms[kProjection];
        viewport_ = s.viewport;
        scale_ = s.vsc[kViewportScale];
        offset_ = s.vsc[kViewportOffset];
        changed_ = true;
    }

    // its viewport is moved as the 2D around it, and its view left as it is
    void MoveViewport(gpu::State& s) {
        Keep(s);
        gpu::Viewport& v = s.viewport;
        float x0 = float(v.x), x1 = float(v.x + v.w), y0 = float(v.y), y1 = float(v.y + v.h);
        Box b{x0, y0, x1, y1};
        Map m = Placed(b, PanelOr(b, Anchor(b)));
        if (OwnConstants(s)) {
            auto& scale = s.vsc[kViewportScale];
            auto& offset = s.vsc[kViewportOffset];
            scale[0] *= m.sx, scale[1] *= m.sy;
            offset[0] = offset[0] * m.sx + m.tx, offset[1] = offset[1] * m.sy + m.ty;
        }
        auto at = [](float p) { return uint32_t(std::max(std::lround(p), 0l)); };
        v.x = at(x0 * m.sx + m.tx), v.y = at(y0 * m.sy + m.ty);
        v.w = std::max(at(x1 * m.sx + m.tx), v.x + 1) - v.x;
        v.h = std::max(at(y1 * m.sy + m.ty), v.y + 1) - v.y;
    }

    // clip x becomes sx x + tx w, y the same
    void ScaleProjection(gpu::State& s, const Map& to) {
        Keep(s);
        auto& m = s.transforms[kProjection];
        for (size_t r = 0; r < 16; r += 4) {
            m[r] = to.sx * m[r] + to.tx * m[r + 3];
            m[r + 1] = to.sy * m[r + 1] + to.ty * m[r + 3];
        }
    }

    // a vertex program ends with the viewport transform, from two constants the library keeps
    void ScaleProgram(gpu::State& s, const Map& to) {
        Keep(s);
        if (!OwnConstants(s)) return;
        auto& scale = s.vsc[kViewportScale];
        auto& offset = s.vsc[kViewportOffset];
        offset[0] += to.tx * scale[0], offset[1] += to.ty * scale[1];
        scale[0] *= to.sx, scale[1] *= to.sy;
    }

    // unless the registers hold something of the title's own
    static bool OwnConstants(const gpu::State& s) {
        const gpu::Viewport& v = s.viewport;
        float half = float(v.w) / 2;
        const auto& scale = s.vsc[kViewportScale];
        const auto& offset = s.vsc[kViewportOffset];
        return scale[0] == half && scale[1] == float(v.h) * -0.5f && offset[0] == float(v.x) + s.ss_offset_x + half;
    }

    // the call
    uint32_t start_ = 0, count_ = 0;
    const uint8_t* indices_ = nullptr;
    // the draw
    bool program_ = false, pre_ = false, on_screen_ = false, ortho_ = false, flat_ = false;
    float w_ = 640, h_ = 480, k_ = 1;
    std::optional<Box> box_;
    uint32_t vertices_ = 0, colour_ = 0;
    bool marker_ = false;         // a target's marker's piece
    std::optional<float> arrow_;  // its arrow's x
    uint32_t fvf_ = 0;
    gpu::VertexShader fvf_layout_;
    // what TitleDrawn puts back
    bool changed_ = false;
    std::array<float, 16> projection_{};
    gpu::Viewport viewport_;
    std::array<float, 4> scale_{}, offset_{};
    // the frame
    Kind kind_ = Kind::Static, logged_kind_ = Kind::Static;
    uint32_t scene_draws_ = 0, flat_draws_ = 0, last_flat_draws_ = 0;
    struct PlayersView {
        uint32_t x, y, w, h, draws;
        bool done;  // its 3D before the HUD is all drawn
    };
    std::vector<PlayersView> views_;
    uint32_t ends_ = 0, late_draws_ = 0;
    bool looked_ = false;  // the frame under way is
    std::bitset<kColumns * kLines> cover_;  // cells flat draws cover
    bool movie_ = false, backdrop_ = false;
    int backdrop_run_ = 0, logged_ = 0;
    Pieces panels_, play_;
    struct Frame3D {
        Box box;
        Map map;
    };
    std::vector<Frame3D> frames_;
    Map posted_;
    // render thread
    Map pre_map_;
    std::vector<uint8_t> moved_;
    interpolation::Interpolator between_;
    PictureWork picture_;
};
Hooks* g_hooks = nullptr;

}  // namespace

void Init() {
    auto hooks = std::make_unique<Hooks>();
    g_hooks = hooks.get();
    gpu::SetRenderHooks(std::move(hooks));
}

float FrameAspect() { return g_static ? k4by3 : g_ratio.load(); }

float Squeeze() { return Wide() && !g_static ? k4by3 / g_ratio.load() : 1.0f; }

bool InPlay() { return g_play; }

void EndScene() {
    if (!g_hooks || !Active() || g_static) return;
    std::lock_guard lock(d3d::Lock());
    g_hooks->EndScene();
}

void EndFrame() {
    if (!g_hooks) return;
    g_markers.EndFrame();
    std::lock_guard lock(d3d::Lock());
    g_hooks->EndFrame();
    g_play = g_hooks->Playing();
}

void NodePlaced(uint32_t node, float x, float y, float z) {
    if (Active() && !g_static) g_markers.NodePlaced(node, x, y, z);
}
void MarkerSeen(uint32_t marker) { g_markers.MarkerSeen(marker); }
void ArrowSeen(uint32_t node) { g_markers.ArrowSeen(node); }
bool NearBracket(float x, float y, float r) { return g_markers.NearBracket(x, y, r); }

}  // namespace widescreen
