// Widescreen, drawn into the game's 4:3 frame: see widescreen.h. The design and the facts about the game are Jedi
// Starfighter Recomp's.
//
// - A 3D draw's projection (or, for a vertex program, the viewport constant it ends with) has its x scaled by k.
// - The HUD is fixed function 3D through an orthographic projection onto the screen's pixels, a piece's world
//   translation its place; menus are the same or pretransformed. Each piece is scaled by k toward an anchor, so it
//   keeps its shape: the middle, or a side of the screen. What is as wide as the screen is left to stretch.
// - A frame with no 3D (menus) or a movie is drawn and shown at 4:3.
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
#include "app/panel.h"
#include "common/interpolation.h"
#include "core/log.h"
#include "gpu/render_hooks.h"
#include "gpu/texture.h"
#include "gpu/vertex.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/d3d8.h"
#include "xdk/hle.h"

namespace widescreen {

uint32_t g_aspect = kAuto;
bool g_hud_edges = false;

namespace {

constexpr float k4by3 = 4.0f / 3.0f;
constexpr float k16by9 = 16.0f / 9.0f;
constexpr float k21by9 = 64.0f / 27.0f;

constexpr uint32_t kView = 2, kProjection = 3, kWorld = 256;  // State::transforms
constexpr uint32_t kViewportScale = 58, kViewportOffset = 59;  // State::vsc
constexpr uint32_t kBackBufferPointer = SYM(D3D_Device) + 0x207C;  // CDevice_BackBuffer in the 4361 layout

// d3d::Post's ids
constexpr uint32_t kPostSqueeze = 1;  // of the pretransformed draws from here on: scale, and what it adds in pixels

std::atomic<float> g_ratio{k4by3};  // of the setting
std::atomic<bool> g_static{true};   // a menu or a movie, 4:3; the game starts with its movies

float SettingRatio() {
    switch (g_aspect) {
        case k4x3: return k4by3;
        case k16x9: return k16by9;
        case k21x9: return k21by9;
        default: break;
    }
    app::Mode m = app::CachedOutput();
    return m.height ? std::clamp(float(m.width) / float(m.height), k4by3, k21by9) : k4by3;
}

bool Wide() { return g_ratio.load() > k4by3 + 0.01f; }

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

    // the marker and its widgets (+0x78 to +0x98: the bracket +0x84, the arrow +0x80, the arcs, the lead triangle)
    void MarkerSeen(uint32_t marker) {
        std::lock_guard lock(m_);
        Seen(widgets_, marker);
        for (uint32_t o = 0x78; o <= 0x98; o += 4) {
            uint32_t w = kernel::R32(marker + o);
            if (w >= 0x00010000u && w < 0x08000000u && !(w & 3)) Seen(widgets_, w);
        }
    }

    void ArrowSeen(uint32_t node) {
        std::lock_guard lock(m_);
        Seen(arrows_, node);
    }

    void EndFrame() {
        std::lock_guard lock(m_);
        frame_++;
        auto old = [&](const auto& e) { return e.frame + kKeep < frame_; };
        std::erase_if(moves_, old);
        std::erase_if(widgets_, old);
        std::erase_if(arrows_, old);
    }

    // a HUD piece's world translation is its place: x and z are the screen's x and y, y its layer. An arrow's x comes
    // with it when the piece is one of an arrow's
    bool IsMarker(float x, float layer, float y, std::optional<float>& arrow) {
        std::lock_guard lock(m_);
        auto same = [&](float nx, float ny) { return std::abs(nx - x) < 0.01f && std::abs(ny - y) < 0.01f; };
        bool marker = std::any_of(moves_.begin(), moves_.end(), [&](const Move& m) { return same(m.x, m.y); }) ||
                      std::any_of(widgets_.begin(), widgets_.end(), [&](const Widget& w) {
                          return Readable(w.node) && same(ReadFloat(w.node + kPlace), ReadFloat(w.node + kPlace + 4));
                      });
        if (!marker) return false;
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
    static constexpr uint32_t kPlace = 0x78;  // a node's x, y, z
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

    // freed since it was seen, its memory may be gone
    static bool Readable(uint32_t node) {
        return mem::IsCommitted(node + kPlace) && mem::IsCommitted(node + kPlace + 11);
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
    std::vector<Widget> widgets_, arrows_;
};
Markers g_markers;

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
        if (!Wide()) {
            Pretransformed(1, 0);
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
            Pretransformed(1, 0);
            return true;
        }
        k_ = Squeeze();
        // the shadow map, drawn from the sun: a colour target with no memory. Not a view of the screen, and the game
        // looks it up where it was drawn
        if (s.rt.header && !s.rt.data) return true;
        marker_ = false;
        arrow_.reset();
        if (pre_) {
            float k = 1, a = 0;
            if (on_screen_) Flat(s, k, a);
            Pretransformed(k, (a + 1) / 2 * w_ * (1 - k));
        } else if (Inset(s)) {
            MoveViewport(s);
        } else if (ortho_) {
            const float* place = &s.transforms[kWorld][12];
            marker_ = g_markers.IsMarker(place[0], place[1], place[2], arrow_);
            NoteFrame();
            float k = 1, a = 0;
            Flat(s, k, a);
            if (k != 1) ScaleProjection(s, k, a);
        } else if (program_) {
            ScaleProgram(s, k_, Centre(s));
        } else if (proj[11] != 0) {
            float a = Centre(s);
            if (on_screen_) InsideFrame(s, a);
            ScaleProjection(s, k_, a);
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

    // after a Swap: what the next frame is, from the one that ended
    void EndFrame() {
        bool counted = Wide();  // else the frame was not looked at: just started, or the setting changed
        g_ratio = SettingRatio();
        backdrop_run_ = backdrop_ ? backdrop_run_ + 1 : 0;
        float covered = Covered();
        // over play: in at half the screen covered, out below a third. Play's HUD covers about a fifth
        Kind now = counted ? Kind::Play : kind_;
        if (Wide() && counted) {
            if (movie_ && !scene_draws_) now = Kind::Static;
            else if (flat_draws_ < 4 && !(kind_ == Kind::Over && covered >= 0.33f)) now = Kind::Play;
            else if (!scene_draws_) now = Kind::Static;
            else if (covered >= (kind_ == Kind::Over ? 0.33f : 0.5f)) now = Kind::Over;
        }
        if (now != logged_kind_ && logged_ < 40) {
            static const char* const kNames[] = {"play", "a screen over play", "a menu or movie, 4:3"};
            logged_++;
            logged_kind_ = now;
            LOGI("widescreen: %s (%u 3D draws, %u flat ones over %.0f%% of the screen)", kNames[int(now)], scene_draws_,
                 flat_draws_, 100 * covered);
        }
        // the sides play's pieces were on, kept while something is over play
        if (kind_ == Kind::Play && now == Kind::Play) play_.Flip();
        else play_.Clear();
        kind_ = now;
        g_static = now == Kind::Static;
        panels_.Flip();
        frames_.clear();
        cover_.reset();
        scene_draws_ = flat_draws_ = 0;
        movie_ = backdrop_ = false;
    }

    // render thread

    void Command(gpu::RenderContext&, const gpu::State&, uint32_t id, const float* p, uint32_t n) override {
        if (id == kPostSqueeze && n == 2) {
            pre_scale_ = p[0];
            pre_add_ = p[1];
        }
    }

    // pretransformed vertices, whose x is the screen's
    bool Geometry(const gpu::State& s, gpu::Assembled& a) override {
        // a draw made again comes back as it was drawn
        if (!between_.Replaying()) Move(a);
        return between_.Geometry(s, a);
    }

    // frame interpolation; there is one RenderHooks for all
    float ReplayRate() override { return between_.Rate(); }
    void KeepDraw(uint32_t n, const gpu::State&) override { between_.NumberDraw(n); }
    void DrawKept() override { between_.EndDraw(); }
    void ReplayDraw(uint32_t n, gpu::State&) override { between_.NumberDraw(n); }
    void DrawReplayed(gpu::State&) override { between_.EndDraw(); }
    void Constants(float (*vsc)[4], gpu::DrawConstants& c, const gpu::TargetBase*, uint32_t) override {
        between_.Constants(vsc, c);
    }
    bool FrameKept(const gpu::Surface&) override { return between_.FrameKept(); }
    void BeginReplay(float t, uint32_t eye) override { between_.BeginReplay(t, eye); }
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
        if (!a.pretransformed || pre_scale_ == 1 || !(a.regs & 1)) return;
        auto move = [&](uint8_t* x) {
            float f;
            std::memcpy(&f, x, 4);
            f = f * pre_scale_ + pre_add_;
            std::memcpy(x, &f, 4);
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
        for (size_t at = e.offset; at + 4 <= moved_.size(); at += vb.stride) move(&moved_[at]);
        vb.src = moved_.data();
    }

    enum class Kind { Play, Over, Static };
    static constexpr uint32_t kColumns = 32, kLines = 24;

    static bool OnScreen(const gpu::State& s) {
        uint32_t back = kernel::R32(kBackBufferPointer);
        return s.rt.data && back && (s.rt.header == back || s.rt.data == kernel::R32(back + 4));
    }

    // the render thread's scale for the pretransformed draws that follow
    void Pretransformed(float k, float add) {
        if (k == posted_scale_ && add == posted_add_) return;
        posted_scale_ = k;
        posted_add_ = add;
        float p[2] = {k, add};
        d3d::Post(kPostSqueeze, p, 2);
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

    // the scale and the anchor of a screen-space draw
    void Flat(const gpu::State& s, float& k, float& a) {
        if (!box_) return;
        if (FullWidth()) {
            bool dark = !(colour_ & 0x00C0C0C0) && (colour_ >> 24) >= 0x20;
            if (box_->y0 <= 0.5f && box_->y1 >= h_ - 1.5f && (s.textures[0] || dark)) backdrop_ = true;
            // over play a panel as wide as the screen goes with the rest; a plain veil or fade covers all of it
            if (kind_ == Kind::Over && s.textures[0]) k = k_;
            return;
        }
        k = k_;
        a = PieceAnchor(*box_, true);
    }

    // where a piece goes: play's rules, or over play the middle, but for the pieces play had against a side
    float PieceAnchor(const Box& b, bool record) {
        if (kind_ == Kind::Over) {
            for (const auto& p : play_.Last())
                if (p.box.Near(b, 2)) return p.anchor;
            return 0;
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
        // the corner panels are in the bottom part, below the crosshair. The top keeps the game's layout
        if (!g_hud_edges || Menu() || b.Cy() < 0.58f * h_) return 0;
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
        return InPanel(b, side) ? side : 0;
    }

    bool InPanel(const Box& b, float side) const {
        return panels_.Find([&](const Pieces::Piece& p) {
            return p.anchor == side && b.Cx() >= p.box.x0 - 8 && b.Cx() <= p.box.x1 + 8 && b.Cy() >= p.box.y0 - 8 &&
                   b.Cy() <= p.box.y1 + 8;
        });
    }

    float PanelOr(const Box& b, float other) const { return InPanel(b, -1) ? -1.0f : InPanel(b, 1) ? 1.0f : other; }

    // A HUD piece that 3D may be drawn in, as the target display's ring has its ship
    void NoteFrame() {
        if (!box_ || frames_.size() >= 64 || FullWidth() || box_->W() < 16 || box_->H() < 16) return;
        frames_.push_back({*box_, PanelOr(*box_, PieceAnchor(*box_, false))});
    }

    // 3D whose origin is in one goes where it went
    void InsideFrame(const gpu::State& s, float& a) const {
        if (frames_.empty()) return;
        float wv[16], wvp[16];
        Multiply(s.transforms[kWorld].data(), s.transforms[kView].data(), wv);
        Multiply(wv, s.transforms[kProjection].data(), wvp);
        if (wvp[15] <= 0) return;
        float x = (wvp[12] / wvp[15] + 1) / 2 * w_, y = (1 - wvp[13] / wvp[15]) / 2 * h_;
        for (auto f = frames_.rbegin(); f != frames_.rend(); ++f) {
            if (x < f->box.x0 || x > f->box.x1 || y < f->box.y0 || y > f->box.y1) continue;
            a = f->anchor;
            return;
        }
    }

    // the anchor of a 3D draw: the middle, or by the HUD's rules for a projection centred elsewhere on the screen
    float Centre(const gpu::State& s) {
        const float* m = s.transforms[kProjection].data();
        if (!on_screen_ || m[11] == 0 || m[15] != 0 || std::abs(m[8] / m[11]) <= 0.05f) return 0;
        float x = (m[8] / m[11] + 1) / 2 * w_, y = (1 - m[9] / m[11]) / 2 * h_;
        return Anchor({x - 4, y - 4, x + 4, y + 4});
    }

    // a viewport smaller than the screen: 3D inside the HUD
    bool Inset(const gpu::State& s) const {
        return on_screen_ && s.viewport.w && s.viewport.h &&
               !(float(s.viewport.w) >= 0.9f * w_ && float(s.viewport.h) >= 0.9f * h_);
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
        float x0 = float(v.x), x1 = float(v.x + v.w);
        Box b{x0, float(v.y), x1, float(v.y + v.h)};
        float at = (PanelOr(b, Anchor(b)) + 1) / 2 * w_;
        ScaleConstants(s, k_, at * (1 - k_));
        v.x = uint32_t(std::lround(at + (x0 - at) * k_));
        v.w = std::max(uint32_t(std::lround(at + (x1 - at) * k_)) - v.x, 1u);
    }

    // clip x becomes k x + a (1 - k) w
    void ScaleProjection(gpu::State& s, float k, float a) {
        Keep(s);
        auto& m = s.transforms[kProjection];
        for (size_t r = 0; r < 16; r += 4) m[r] = k * m[r] + a * (1 - k) * m[r + 3];
    }

    // a vertex program ends with the viewport transform, from two constants the library keeps
    void ScaleProgram(gpu::State& s, float k, float a) {
        Keep(s);
        const gpu::Viewport& v = s.viewport;
        ScaleConstants(s, k, (s.vsc[kViewportOffset][0] + a * float(v.w) / 2) * (1 - k));
    }

    // unless the registers hold something of the title's own
    static void ScaleConstants(gpu::State& s, float k, float add) {
        const gpu::Viewport& v = s.viewport;
        float half = float(v.w) / 2;
        auto& scale = s.vsc[kViewportScale];
        auto& offset = s.vsc[kViewportOffset];
        if (scale[0] != half || scale[1] != float(v.h) * -0.5f || offset[0] != float(v.x) + s.ss_offset_x + half) return;
        scale[0] *= k;
        offset[0] = offset[0] * k + add;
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
    uint32_t scene_draws_ = 0, flat_draws_ = 0;
    std::bitset<kColumns * kLines> cover_;  // cells flat draws cover
    bool movie_ = false, backdrop_ = false;
    int backdrop_run_ = 0, logged_ = 0;
    Pieces panels_, play_;
    std::vector<Pieces::Piece> frames_;
    float posted_scale_ = 1, posted_add_ = 0;
    // render thread
    float pre_scale_ = 1, pre_add_ = 0;
    std::vector<uint8_t> moved_;
    interpolation::Interpolator between_;
};
Hooks* g_hooks = nullptr;

void DrawRows() {
    static const char* const kNames[] = {"AUTOMATIC", "4:3", "16:9", "21:9"};
    uint32_t aspect = std::min<uint32_t>(g_aspect, kAspects - 1);
    if (int step = app::panel::OptionRow("ASPECT RATIO", kNames[aspect])) {
        g_aspect = uint32_t(app::panel::Wrap(int(aspect), step, kAspects));
        app::Save();
    }
    if (app::panel::OptionRow("HUD POSITION", g_hud_edges ? "SCREEN EDGES" : "CENTRED")) {
        g_hud_edges = !g_hud_edges;
        app::Save();
    }
}

void RestoreRows() {
    g_aspect = kAuto;
    g_hud_edges = false;
}

}  // namespace

void Init() {
    auto hooks = std::make_unique<Hooks>();
    g_hooks = hooks.get();
    gpu::SetRenderHooks(std::move(hooks));
    app::panel::AddRows({"RENDER RESOLUTION", DrawRows, RestoreRows});
}

float FrameAspect() { return g_static ? k4by3 : g_ratio.load(); }

float Squeeze() { return Wide() && !g_static ? k4by3 / g_ratio.load() : 1.0f; }

void EndFrame() {
    if (!g_hooks) return;
    g_markers.EndFrame();
    std::lock_guard lock(d3d::Lock());
    g_hooks->EndFrame();
}

void NodePlaced(uint32_t node, float x, float y, float z) {
    if (Squeeze() < 1) g_markers.NodePlaced(node, x, y, z);
}
void MarkerSeen(uint32_t marker) { g_markers.MarkerSeen(marker); }
void ArrowSeen(uint32_t node) { g_markers.ArrowSeen(node); }

}  // namespace widescreen
