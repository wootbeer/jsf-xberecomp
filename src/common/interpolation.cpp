// See interpolation.h. The rules for pairing are Jedi Starfighter Recomp's, but by object: all that is drawn with one
// matrix moves together, so the passes over a mesh cannot come apart.
//
// - Only positions are blended: the matrix a fixed function draw has, or the four rows each of the game's vertex
//   programs multiplies the position by. Light, fog and textures are the newer frame's.
// - An object is paired with the one that drew the same things in the frame before, the nearest first in the world.
// - One with no clear partner, or that jumped, is drawn where it is now from where the camera was.
// - After a cut nothing is blended.
#include "common/interpolation.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <tuple>

#include "app/app.h"
#include "app/panel.h"
#include "core/log.h"
#include "gpu/texture.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace interpolation {

bool g_on = false;

namespace {

constexpr uint32_t kView = 2, kProjection = 3, kWorld = 256;  // State::transforms
constexpr size_t kPositionRow = 150;  // State::vsc: x, y, z and w of the position, in all 12 of the game's programs
constexpr uint64_t kReplayTarget = 1ull << 33;  // of a target's key, between its address and its size
constexpr uint32_t kSlowestDisplay = 75;        // no pictures between for one this slow

using Matrix = std::array<double, 16>;

Matrix Mul(const Matrix& a, const Matrix& b) {
    Matrix o{};
    for (size_t r = 0; r < 4; r++)
        for (size_t c = 0; c < 4; c++)
            for (size_t k = 0; k < 4; k++) o[r * 4 + c] += a[r * 4 + k] * b[k * 4 + c];
    return o;
}

// a Direct3D matrix the other way round
Matrix Turned(const std::array<float, 16>& m) {
    Matrix o;
    for (size_t r = 0; r < 4; r++)
        for (size_t c = 0; c < 4; c++) o[r * 4 + c] = m[c * 4 + r];
    return o;
}

bool Invert(const Matrix& m, Matrix& out) {
    double a[4][8] = {};
    for (size_t r = 0; r < 4; r++) {
        for (size_t c = 0; c < 4; c++) a[r][c] = m[r * 4 + c];
        a[r][4 + r] = 1;
    }
    for (size_t c = 0; c < 4; c++) {
        size_t p = c;
        for (size_t r = c + 1; r < 4; r++)
            if (std::abs(a[r][c]) > std::abs(a[p][c])) p = r;
        if (!(std::abs(a[p][c]) > 1e-12)) return false;
        std::swap(a[p], a[c]);
        double d = a[c][c];
        for (double& v : a[c]) v /= d;
        for (size_t r = 0; r < 4; r++) {
            if (r == c) continue;
            double f = a[r][c];
            for (size_t k = 0; k < 8; k++) a[r][k] -= f * a[c][k];
        }
    }
    for (size_t r = 0; r < 4; r++)
        for (size_t c = 0; c < 4; c++) out[r * 4 + c] = a[r][4 + c];
    return true;
}

template <typename T>
bool Finite(const T& m) {
    return std::all_of(m.begin(), m.end(), [](auto v) { return std::isfinite(v); });
}

double Length(double x, double y, double z) { return std::sqrt(x * x + y * y + z * z); }

// where a clip space matrix puts its origin on the screen, -1 to 1; false behind the eye
template <typename T>
bool Origin(const T& m, double& x, double& y) {
    double w = m[15];
    if (!(w > 1e-4)) return false;
    x = m[3] / w;
    y = m[7] / w;
    return true;
}

// turned by over 60 degrees or grown to over twice the size, in a frame
bool Reshaped(const Matrix& a, const Matrix& b) {
    for (size_t c = 0; c < 3; c++) {
        double la = Length(a[c], a[4 + c], a[8 + c]), lb = Length(b[c], b[4 + c], b[8 + c]);
        if (la > 2 * lb || lb > 2 * la) return true;
        double dot = a[c] * b[c] + a[4 + c] * b[4 + c] + a[8 + c] * b[8 + c];
        if (dot < 0.5 * la * lb) return true;
    }
    return false;
}

void DrawRow() {
    if (app::panel::OptionRow("FRAME INTERPOLATION", g_on ? "ON" : "OFF")) {
        g_on = !g_on;
        app::Save();
    }
}

void RestoreRow() { g_on = false; }

}  // namespace

void Init() { app::panel::AddRows({"RENDER RESOLUTION", DrawRow, RestoreRow}); }

uint8_t* Interpolator::Memory::Keep(const void* p, size_t n) {
    size_t at = (used_ + 15) & ~size_t(15);
    while (chunk_ < chunks_.size() && at + n > chunks_[chunk_].size) {
        chunk_++;
        at = 0;
    }
    if (chunk_ == chunks_.size()) {
        size_t size = std::max(kChunk, n);
        chunks_.push_back({std::make_unique_for_overwrite<uint8_t[]>(size), size});
        at = 0;
    }
    used_ = at + n;
    uint8_t* to = chunks_[chunk_].p.get() + at;
    if (n) std::memcpy(to, p, n);
    return to;
}

void Interpolator::Frame::Clear() {
    first.clear();
    draws.clear();
    objects.clear();
    cameras.clear();
    links.clear();
    object_of.clear();
    camera_of.clear();
    memory.Clear();
}

float Interpolator::Rate() {
    presents_++;
    uint32_t hz = g_on ? app::RefreshRate() : 0;
    return hz > kSlowestDisplay ? float(hz) : 0;
}

void Interpolator::NumberDraw(uint32_t n) {
    draw_ = n;
    if (!replaying_) {
        if (n < now_->first.size()) now_->Clear();  // a frame given up
        now_->first.resize(n + 1, uint32_t(now_->draws.size()));
        return;
    }
    const auto& first = kept_->first;
    next_ = n < first.size() ? first[n] : 0;
    end_ = n + 1 < first.size() ? first[n + 1] : n < first.size() ? uint32_t(kept_->draws.size()) : 0;
}

void Interpolator::CopyLayout(const gpu::Assembled& from, gpu::Assembled& to) {
    to.regs = from.regs;
    to.vertex_count = from.vertex_count;
    to.topology = from.topology;
    to.strip = from.strip;
    to.pretransformed = from.pretransformed;
    to.mesh = from.mesh;
    to.decode = from.decode;
    to.elements = from.elements;
    to.buffers = from.buffers;
    to.buffer_count = from.buffer_count;
    to.index_src = from.index_src;
    to.index16 = from.index16;
    to.index_count = from.index_count;
    to.draw_count = from.draw_count;
    to.base_vertex = from.base_vertex;
}

bool Interpolator::Geometry(const gpu::State& s, gpu::Assembled& a) {
    if (draw_ < 0) return !replaying_;
    if (replaying_) {
        if (next_ >= end_) return false;
        const Draw& d = kept_->draws[next_++];
        draw_ = next_ - 1;
        CopyLayout(d.geometry, a);
        // the renderers ask only whether there are any
        if (d.converted == a.vertices.empty()) a.vertices.resize(d.converted ? 1 : 0);
        return true;
    }

    draw_ = int64_t(now_->draws.size());
    Draw& d = now_->draws.emplace_back();
    CopyLayout(a, d.geometry);
    d.converted = !a.vertices.empty();
    for (uint32_t i = 0; i < a.buffer_count; i++) {
        if (a.buffers[i].src) d.geometry.buffers[i].src = now_->memory.Keep(a.buffers[i].src, a.buffers[i].bytes);
    }
    if (a.index_count) {
        d.geometry.index_src = now_->memory.Keep(a.index_src, size_t(a.index_count) * (a.index16 ? 2 : 4));
    }

    d.program = (s.vs_handle & 1) && s.vs && !s.vs->program.empty();
    // The shadow map, a colour surface with no memory, stays the newer frame's: what it falls on is looked up in it by
    // where that is in the newer frame
    blend_ = !a.pretransformed && !(s.rt.header && !s.rt.data);
    if (!blend_) return true;
    if (d.program) std::memcpy(rows_.data(), s.vsc[kPositionRow].data(), sizeof(rows_));
    world_ = Turned(s.transforms[kWorld]);
    camera_ = FindCamera(s, d.program);
    uint32_t w = 0, h = 0;
    gpu::SurfaceSize(s.rt.header ? s.rt : s.zs, w, h);
    uint64_t what[7] = {a.mesh, uint64_t(a.vertex_count) << 32 | a.index_count, 0,
                        d.program ? uint64_t(reinterpret_cast<uintptr_t>(s.vs.get())) : s.vs_handle,
                        d.program, uint64_t(w) << 32 | h, uint64_t(a.draw_count)};
    // the header's address is a copy's: the texture is its data
    if (s.textures[0]) what[2] = kernel::R32(s.textures[0] + 4);
    key_ = gpu::Hash(what, sizeof(what));
    return true;
}

// the state's view and projection, among the frame's
int32_t Interpolator::FindCamera(const gpu::State& s, bool program) {
    const auto& view = s.transforms[kView];
    const auto& projection = s.transforms[kProjection];
    uint32_t w = 640, h = 480;
    gpu::SurfaceSize(s.rt.header ? s.rt : s.zs, w, h);
    const auto& v = s.viewport;
    // as the renderers' FillTransformConstants has it
    std::array<float, 16> port = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    if (!program && w && h) {
        port[0] = float(v.w) / float(w);
        port[5] = float(v.h) / float(h);
        port[10] = v.max_z - v.min_z;
        port[12] = (2.0f * float(v.x) + float(v.w)) / float(w) - 1;
        port[13] = 1 - (2.0f * float(v.y) + float(v.h)) / float(h);
        port[14] = v.min_z;
    }
    uint64_t key = gpu::Hash(view.data(), sizeof(view), program);
    key = gpu::Hash(projection.data(), sizeof(projection), key);
    key = gpu::Hash(port.data(), sizeof(port), key);
    auto [it, made] = now_->camera_of.try_emplace(key, uint32_t(now_->cameras.size()));
    if (made) {
        Camera c{};
        c.m = Mul(Turned(port), Mul(Turned(projection), Turned(view)));
        c.invertible = Finite(c.m) && Invert(c.m, c.inverse);
        c.perspective = projection[11] != 0;
        c.forward = {view[2], view[6], view[10]};
        now_->cameras.push_back(c);
    }
    now_->cameras[it->second].draws++;
    return int32_t(it->second);
}

void Interpolator::AddObject(Draw& d, const Rows& rows) {
    if (!Finite(rows)) return;
    uint64_t key = gpu::Hash(rows.data(), sizeof(rows), d.program);
    auto [it, made] = now_->object_of.try_emplace(key, uint32_t(now_->objects.size()));
    if (made) {
        Object o{};
        o.rows = o.before = rows;
        o.program = d.program;
        o.camera = camera_;
        const Camera& c = now_->cameras[size_t(camera_)];
        if (!d.program) {
            o.world = world_;
            o.has_world = c.invertible && Finite(world_);
        } else if (c.invertible) {
            // a program's rows are the game's own work: whether the view in the state is in them shows in what is left
            Matrix m;
            std::copy(rows.begin(), rows.end(), m.begin());
            o.world = Mul(c.inverse, m);
            const double* w = &o.world[12];
            double size = Length(o.world[0], o.world[4], o.world[8]);
            o.has_world = Finite(o.world) && size > 0 && Length(w[0], w[1], w[2]) < 1e-3 * size &&
                          std::abs(w[3] - 1) < 1e-2;
        }
        now_->objects.push_back(o);
    }
    d.object = int32_t(it->second);
    now_->links.push_back({key_, it->second});
}

void Interpolator::Constants(float (*vsc)[4], gpu::DrawConstants& c) {
    if (draw_ < 0) return;
    if (!replaying_) {
        if (!blend_) return;
        Draw& d = now_->draws[size_t(draw_)];
        if (!d.program) std::copy(std::begin(c.wvp), std::end(c.wvp), rows_.begin());
        AddObject(d, rows_);
        blend_ = false;
        return;
    }
    const Draw& d = kept_->draws[size_t(draw_)];
    if (d.object < 0 || !kept_->objects[size_t(d.object)].moved) return;
    const Object& o = kept_->objects[size_t(d.object)];
    Rows rows;
    for (size_t i = 0; i < rows.size(); i++) rows[i] = o.before[i] * (1 - t_) + o.rows[i] * t_;
    if (d.program) std::memcpy(vsc[kPositionRow], rows.data(), sizeof(rows));
    else std::copy(rows.begin(), rows.end(), std::begin(c.wvp));
}

bool Interpolator::FrameKept() {
    Frame* old = last_;
    last_ = kept_;
    kept_ = now_;
    now_ = old;
    now_->Clear();
    kept_->number = presents_;
    bool follows = last_->number && last_->number + 1 == presents_;
    return follows && Pair(*kept_, *last_);
}

// finds each object's place in the frame before; false when there is nothing to show between the two
bool Interpolator::Pair(Frame& now, const Frame& last) {
    auto unique = [](std::vector<Link> l, bool by_object) {
        std::sort(l.begin(), l.end(), [&](const Link& a, const Link& b) {
            return by_object ? std::pair(a.object, a.key) < std::pair(b.object, b.key) : a < b;
        });
        l.erase(std::unique(l.begin(), l.end()), l.end());
        return l;
    };
    std::vector<Link> links = unique(now.links, true), before = unique(last.links, false);

    struct Candidate {
        double d;
        uint32_t now, last;
    };
    std::vector<Candidate> all;
    std::vector<double> nearest(now.objects.size(), 1e300);
    std::vector<uint32_t> votes(last.objects.size()), seen;
    constexpr ptrdiff_t kMostAlike = 512;

    auto distance = [&](const Object& o, const Object& p) {
        double d = 0;
        if (o.has_world && p.has_world) {
            double still[3], going[3];
            for (size_t i = 0; i < 3; i++) {
                still[i] = o.world[i * 4 + 3] - p.world[i * 4 + 3];
                going[i] = still[i] - p.velocity[i];
            }
            // in a formation the next ship is as near as its own last place: also from where it was going
            d = std::min(Length(still[0], still[1], still[2]), Length(going[0], going[1], going[2]));
            for (size_t r = 0; r < 3; r++)
                for (size_t c = 0; c < 3; c++) d += std::abs(o.world[r * 4 + c] - p.world[r * 4 + c]);
        } else {
            for (size_t i = 0; i < 16; i++) d += std::abs(double(o.rows[i]) - double(p.rows[i]));
        }
        return d;
    };

    for (size_t i = 0; i < links.size();) {
        uint32_t n = links[i].object;
        uint32_t most = 0;
        for (; i < links.size() && links[i].object == n; i++) {
            auto it = std::lower_bound(before.begin(), before.end(), Link{links[i].key, 0});
            for (auto end = it + std::min(kMostAlike, before.end() - it); it != end && it->key == links[i].key; ++it) {
                if (!votes[it->object]) seen.push_back(it->object);
                most = std::max(most, ++votes[it->object]);
            }
        }
        for (uint32_t p : seen) {
            if (votes[p] * 2 >= most) {
                double order = std::abs(double(p) / double(last.objects.size()) - double(n) / double(now.objects.size()));
                double d = distance(now.objects[n], last.objects[p]) + 1e-6 * order;
                nearest[n] = std::min(nearest[n], d);
                all.push_back({d, n, p});
            }
            votes[p] = 0;
        }
        seen.clear();
    }
    std::sort(all.begin(), all.end(), [](const Candidate& a, const Candidate& b) {
        return std::tie(a.d, a.now, a.last) < std::tie(b.d, b.now, b.last);
    });
    std::vector<int32_t> partner(now.objects.size(), -1);
    std::vector<bool> taken(last.objects.size());
    std::vector<std::unordered_map<int32_t, uint32_t>> cameras(now.cameras.size());
    for (const Candidate& c : all) {
        if (partner[c.now] != -1 || taken[c.last]) continue;
        // its nearest went to another: what is left can be far
        if (c.d > 2 * nearest[c.now] + 1e-3) {
            partner[c.now] = -2;
            continue;
        }
        partner[c.now] = int32_t(c.last);
        taken[c.last] = true;
        cameras[size_t(now.objects[c.now].camera)][last.objects[c.last].camera]++;
    }

    // the cameras, by what was seen through them
    int32_t main = -1;
    for (size_t i = 0; i < now.cameras.size(); i++) {
        Camera& c = now.cameras[i];
        uint32_t most = 0;
        for (auto [p, n] : cameras[i]) {
            if (n < most || last.cameras[size_t(p)].perspective != c.perspective) continue;
            most = n;
            c.before = p;
        }
        if (c.perspective && (main < 0 || c.draws > now.cameras[size_t(main)].draws)) main = int32_t(i);
    }
    if (main < 0) return false;  // menus and movies
    const Camera& view = now.cameras[size_t(main)];
    if (view.before < 0) return false;
    const auto &f = view.forward, &g = last.cameras[size_t(view.before)].forward;
    bool cut = f[0] * g[0] + f[1] * g[1] + f[2] * g[2] < 0.94f;  // 20 degrees

    uint32_t moved = 0, on_screen = 0, jumped = 0, alone = 0;
    for (size_t i = 0; i < now.objects.size(); i++) {
        Object& o = now.objects[i];
        const Camera& c = now.cameras[size_t(o.camera)];
        const Camera* was = c.before >= 0 ? &last.cameras[size_t(c.before)] : nullptr;
        const Object* p = partner[i] >= 0 ? &last.objects[size_t(partner[i])] : nullptr;
        double x = 0, y = 0, px = 0, py = 0;
        bool shown = Origin(o.rows, x, y) && std::abs(x) < 1.5 && std::abs(y) < 1.5;
        if (p) {
            if (o.has_world && p->has_world) {
                for (size_t k = 0; k < 3; k++) o.velocity[k] = o.world[k * 4 + 3] - p->world[k * 4 + 3];
            }
            if (c.perspective && shown) {
                on_screen++;
                if (!Origin(p->rows, px, py) || std::hypot(x - px, y - py) > 0.3) jumped++;
            }
            // its own move, seen by the camera there is now
            bool jump = false;
            if (o.has_world && p->has_world) {
                Matrix m = Mul(c.m, p->world);
                jump = Reshaped(o.world, p->world) ||
                       (shown && (!Origin(m, px, py) || std::hypot(x - px, y - py) > (c.perspective ? 0.5 : 0.25)));
            } else if (shown) {
                jump = !Origin(p->rows, px, py) || std::hypot(x - px, y - py) > 0.25;
            }
            if (jump) p = nullptr;
        }
        if (p) {
            o.before = p->rows;
        } else if (c.perspective && was && o.has_world) {
            alone++;
            Matrix m = Mul(was->m, o.world);
            for (size_t k = 0; k < 16; k++) o.before[k] = float(m[k]);
            if (!Finite(o.before)) o.before = o.rows;
        } else {
            alone++;
        }
        o.moved = o.before != o.rows;
        moved += o.moved;
    }
    cut = cut || (on_screen >= 8 && jumped * 2 > on_screen);
    if (logged_ < 20 && moved && (cut || presents_ % 600 == 0)) {
        logged_++;
        LOGI("interpolation: %zu objects, %u moved, %u with no partner%s", now.objects.size(), moved, alone,
             cut ? ", a cut" : "");
    }
    return moved && !cut;
}

void Interpolator::BeginReplay(float t, uint32_t /*eye*/) {
    t_ = std::clamp(t, 0.0f, 1.0f);
    replaying_ = true;
    draw_ = -1;
    drawn_.clear();
}

void Interpolator::TargetKey(const gpu::Surface& s, bool depth, uint64_t& key) {
    if (!replaying_) return;
    key |= kReplayTarget;
    drawn_.insert(uint64_t(mem::VirtualFromPhysical(s.data)) << 1 | (depth ? 1 : 0));
}

void Interpolator::Sample(uint32_t data, bool depth, uint64_t& key) const {
    if (replaying_ && drawn_.contains(uint64_t(data) << 1 | (depth ? 1 : 0))) key |= kReplayTarget;
}

}  // namespace interpolation
