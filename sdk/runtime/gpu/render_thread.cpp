// The Direct3D 12 backend on a thread of its own. The title's render thread records each call with what the console
// takes at call time (state changes, resource headers, indices, rects) and goes on; vertex, texture and surface memory
// are read when the draw runs, as the console's GPU reads them after the call returns. The XDK's fences, busy checks
// and locks wait for that.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <smmintrin.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app/app.h"
#include "core/diag.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "gpu/capture.h"
#include "gpu/display_clock.h"
#include "gpu/render_hooks.h"
#include "gpu/simple_dirty.h"
#include "kernel/kernel.h"
#include "kernel/memory.h"

namespace gpu {

namespace {

// commands handed over at once, so the render thread keeps close behind and a wait is short
constexpr uint32_t kBatchCommands = 64;

// resource headers the render thread reads: common, data, lock, format, size
constexpr uint32_t kHeaderBytes = 20, kHeaderSlot = 32;
constexpr uint32_t kHeaderRing = 1u << 20;  // guest memory for header copies; a copy is renewed after half a ring

// Vertex buffers the title fills again every frame (its gauges): drawn from copies, or it would wait at each refill for
// all of the frame before to be drawn. A quarter of the ring a frame, for up to three are drawn from at once
constexpr uint32_t kCopyRing = 1u << 20, kMostCopied = 16u << 10, kMostCopiedIndices = 4096;

enum class WaitFor : uint8_t { ReadBack, Resource, Fence, Flush, Copy, Frame, Count };

enum class Op : uint8_t {
    State, Draw, Clear, Copy, Present, Sync, RecordLate, Flush, Gamma, ClearReport, GetReport, Command, Quiet
};

struct Cmd {
    Op op;
    uint32_t a = 0, b = 0, c = 0, d = 0;
    float f = 0, g = 0;
    uint32_t data = 0, size = 0;  // bytes in Batch::bytes
    int32_t vs = -1, ps = -1;     // index in Batch::vs / ps: the shader changed
    Surface s1, s2;
};

struct Batch {
    uint64_t id = 0;
    std::vector<Cmd> cmds;
    std::vector<uint8_t> bytes;
    std::vector<std::shared_ptr<VertexShader>> vs;
    std::vector<std::shared_ptr<PixelShader>> ps;
};

// the plain data in State, around its shader pointers and the resource headers (sent as copies); of the transforms only
// view, projection, texture and world are drawn with
struct Range {
    size_t off, len;
};
size_t At(const State& s, const void* p) { return size_t(static_cast<const uint8_t*>(p) - reinterpret_cast<const uint8_t*>(&s)); }
std::vector<Range> StateRanges() {
    static const State s;
    return {
        {At(s, &s.rs), At(s, &s.textures) - At(s, &s.rs)},  // simple goes by SendSimple
        {At(s, &s.index_buffer), At(s, &s.vs) - At(s, &s.index_buffer)},
        {At(s, &s.vsc), At(s, &s.rt) - At(s, &s.vsc)},
        {At(s, &s.scissor_count), At(s, &s.transforms) - At(s, &s.scissor_count)},
        {At(s, &s.transforms[2]), 2 * sizeof(s.transforms[0])},
        {At(s, &s.transforms[16]), 4 * sizeof(s.transforms[0])},
        {At(s, &s.transforms[256]), sizeof(s.transforms[0])},
        {At(s, &s.material), sizeof(State) - At(s, &s.material)},
    };
}

// equal bytes, 16 at a time: most of the state is compared on every draw
bool Same(const uint8_t* a, const uint8_t* b, size_t n) {
    size_t i = 0;
    __m128i diff = _mm_setzero_si128();
    for (; i + 16 <= n; i += 16)
        diff = _mm_or_si128(diff, _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a + i)),
                                                _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + i))));
    if (!_mm_testz_si128(diff, diff)) return false;
    return i == n || !std::memcmp(a + i, b + i, n - i);
}

using Clock = std::chrono::steady_clock;
using Seconds = std::chrono::duration<double>;
Clock::duration Ticks(Seconds s) { return std::chrono::duration_cast<Clock::duration>(s); }
uint64_t Ns(Clock::time_point t) { return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t).count()); }

class Threaded final : public Backend {
public:
    // live: inner follows the renderer setting and falls back to the others; renderer: the one inner is
    Threaded(std::unique_ptr<Backend> inner, bool live, app::Renderer renderer)
        : inner_(std::move(inner)), live_(live), renderer_(renderer), ranges_(StateRanges()) {
        ring_ = mem::AllocSystem(kHeaderRing, 64);
        mem::LeaveOut(kHeaderRing);
        copies_ = mem::AllocSystem(kCopyRing, 64);
        mem::LeaveOut(kCopyRing);
        cur_ = NewBatch();
        std::thread([this] { Run(); }).detach();
    }
    ~Threaded() override {
        {
            std::lock_guard lock(m_);
            stop_ = true;
        }
        cv_.notify_all();
        std::unique_lock lock(m_);
        // at exit the worker may be gone mid-batch: then the inner backend is left, not freed under it
        if (!done_cv_.wait_for(lock, std::chrono::milliseconds(500), [&] { return exited_; })) (void)inner_.release();
    }

    bool Init(uint32_t width, uint32_t height) override {
        width_ = width;
        height_ = height;
        if (inner_->Init(width, height)) return true;
        if (!live_) return false;
        LOGE("Renderer: %s could not be started", app::RendererName(renderer_));
        return StartOther(renderer_);
    }

    void Draw(const State& s, uint32_t prim, uint32_t start, uint32_t count, const uint8_t* indices) override {
        if (g_calls) NoteDraw(s, prim, count);
        auto t = Clock::now();
        if (!refilled_.empty()) CopyRefilled(s, start, count, indices);
        SendState(s);
        Cmd c{Op::Draw};
        c.a = prim;
        c.b = start;
        c.c = count;
        if (indices) {
            c.d = 1;
            c.data = Put(indices, size_t(count) * 2);
        }
        cur_->cmds.push_back(c);
        for (uint32_t tex : s.textures) Use(tex);
        for (uint32_t pal : s.palettes) Use(pal);
        for (size_t i = 0; i < s.streams.size(); i++)
            if (!copied_[i]) Use(s.streams[i].vb);
        copied_ = {};
        Use(s.rt.header);
        Use(s.zs.header);
        Written(s.rt);
        if (cur_->cmds.size() >= kBatchCommands) Submit();
        g_perf_capture_ns += Ns(t);
    }

    void Clear(const State& s, uint32_t count, const uint8_t* rects, uint32_t flags, uint32_t color, float z, uint32_t stencil) override {
        if (g_calls) {
            g_calls.Add("clear rt %08X ds %08X flags %X colour %08X z %g stencil %u", s.rt.data, s.zs.data, flags, color, z,
                        stencil);
        }
        auto t = Clock::now();
        SendState(s);
        Cmd c{Op::Clear};
        c.a = count;
        c.b = flags;
        c.c = color;
        c.d = stencil;
        c.f = z;
        if (count && rects) {
            c.data = Put(rects, size_t(count) * 16);
            c.size = count * 16;
        }
        cur_->cmds.push_back(c);
        Use(s.rt.header);
        Use(s.zs.header);
        if (flags & kClearTarget) Written(s.rt);
        g_perf_capture_ns += Ns(t);
    }

    // passes it runs may draw into the bound targets
    void Command(const State& s, uint32_t id, const float* p, uint32_t n) override {
        if (g_calls) g_calls.Add("command %u rt %08X ds %08X", id, s.rt.data, s.zs.data);
        auto t = Clock::now();
        SendState(s);
        Cmd c{Op::Command};
        c.a = id;
        c.b = n;
        if (n) c.data = Put(p, n * sizeof(float));
        cur_->cmds.push_back(c);
        Use(s.rt.header);
        Use(s.zs.header);
        Written(s.rt);
        g_perf_capture_ns += Ns(t);
    }

    // rects and points are taken now; the copy itself, CPU or GPU, runs in order like the console's
    void Copy(const Surface& src, const Surface& dst, uint32_t count, uint32_t src_rects, uint32_t dst_points,
              float src_kx, float src_ky) override {
        if (g_calls) g_calls.Add("copy %08X to %08X rects %u", src.data, dst.data, count);
        auto t = Clock::now();
        Cmd c{Op::Copy};
        c.a = count;
        c.f = src_kx;
        c.g = src_ky;
        c.b = count && src_rects ? Scratch(kernel::HostPtr(src_rects), count * 16) : 0;
        c.c = count && dst_points ? Scratch(kernel::HostPtr(dst_points), count * 8) : 0;
        c.s1 = src;
        c.s1.header = Header(src.header);
        c.s2 = dst;
        c.s2.header = Header(dst.header);
        cur_->cmds.push_back(c);
        Use(src.header);
        Use(dst.header);
        Written(dst);
        g_perf_capture_ns += Ns(t);
    }

    void Present(const Surface& front) override {
        bool capture = !g_calls && g_capture.exchange(false);
        if (g_calls) FinishCalls(front);
        if (capture) {
            g_capture_dir = CaptureFolder();
            g_calls.Open(g_capture_dir);
        }
        auto t = Clock::now();
        // what the title waits for is not to wait for the display too
        if (!cur_->cmds.empty()) Submit();
        copied_bytes_ = 0;
        copied_frame_++;
        Cmd c{Op::Present};
        c.a = capture;
        c.f = app::FrameAspect();
        c.s1 = front;
        c.s1.header = Header(front.header);
        cur_->cmds.push_back(c);
        Use(front.header);
        uint64_t id = Submit();
        g_perf_capture_ns += Ns(t);
        // the title records one frame while the one before it draws, on the GPU too: a GPU bound frame rate then paces
        // the game like a frame rate cap, and the frame times the game measures match the frames shown
        title_waits_ = true;
        Wait(last_present_, WaitFor::Frame, nullptr);
        auto waits = Clock::now();
        uint64_t shown = presents_ ? shown_[(presents_ - 1) % shown_.size()].load() : 0;
        if (shown) inner_->WaitGpuFrame(shown - 1);
        title_waited_ += Ns(waits);
        title_waits_ = false;
        presents_++;
        last_present_ = id;
        if (!live_) return;
        if (inner_->Lost()) {
            Recover();
        } else if (Renderer(app::Get().renderer) != renderer_) {
            SwapRenderer();
        }
    }

    void Sync(uint32_t data, uint32_t) override { ReadBack(data, false); }

    bool ReadPicture(uint32_t data, kernel::HostPicture& out) override {
        Quiet();  // inner_ is this thread's while the render thread is idle
        return inner_->ReadPicture(data, out);
    }

    void SyncLate(uint32_t data) override {
        if (g_calls) g_calls.Add("lock of %08X without a wait", data);
        if (!inner_->DeliverLate(data)) {
            if (diag::Perf()) LOG_FIRST(16, "render thread: no finished copy of %08X for a NOOVERWRITE lock, reading it back now", data);
            // guest memory is current for a surface the GPU never drew
            if (read_.count(data)) written_.insert(data);
            ReadBack(data, true);
        }
        Cmd c{Op::RecordLate};
        c.a = data;
        cur_->cmds.push_back(c);
    }

    void Flush() override {
        if (g_calls) g_calls.Add("wait until the gpu is idle");
        cur_->cmds.push_back(Cmd{Op::Flush});
        Wait(Submit(), WaitFor::Flush, "flush");
    }

    void SetGamma(const uint8_t* ramp) override {
        ramp_.assign(ramp, ramp + 768);
        Cmd c{Op::Gamma};
        c.data = Put(ramp, 768);
        cur_->cmds.push_back(c);
    }

    void ClearReport() override {
        if (g_calls) g_calls.Add("visibility count cleared");
        cur_->cmds.push_back(Cmd{Op::ClearReport});
    }
    void GetReport(uint32_t report) override {
        if (g_calls) g_calls.Add("visibility count to %08X", report);
        Cmd c{Op::GetReport};
        c.a = report;
        cur_->cmds.push_back(c);
    }

    uint32_t Fence() override { return uint32_t(cur_->id); }
    bool FencePending(uint32_t fence) override { return fence > done_.load(); }
    void WaitFence(uint32_t fence) override { Wait(fence, WaitFor::Fence, "fence"); }
    bool Busy(uint32_t resource) override {
        auto it = last_use_.find(resource);
        return it != last_use_.end() && it->second > done_.load();
    }
    void WaitResource(uint32_t resource) override {
        auto it = last_use_.find(resource);
        if (it == last_use_.end() || it->second <= done_.load()) return;
        if ((kernel::R32(resource) & 0x70000) == 0) refilled_.try_emplace(resource);
        Wait(it->second, WaitFor::Resource, "resource");
    }

private:
    // named as the renderer's draw lines in frame.txt
    void NoteDraw(const State& s, uint32_t prim, uint32_t count) {
        g_calls.Add("draw rt %08X ds %08X prim %u count %u vs %08X ps %08X", s.rt.data, s.zs.data, prim, count, s.vs_handle,
                    s.ps ? s.ps->handle : 0);
    }

    // the title stands still here with the frame's calls made, so its memory is what they were made from
    void FinishCalls(const Surface& front) {
        g_calls.Add("present %08X", front.data);
        g_calls.Close();
        kernel::WriteState(g_capture_dir);
    }

    // on the title's thread with the render thread idle: the title's own calls to inner_ (DeliverLate, WaitGpuFrame)
    // are on this thread too
    void SwapRenderer() {
        app::Renderer want = Renderer(app::Get().renderer);
        app::Renderer was = renderer_;
        Quiet();
        LOGR("Renderer: %s to %s", app::RendererName(was), app::RendererName(want));
        inner_.reset();
        inner_ = CreateRenderer(want);
        if (!inner_->Init(width_, height_)) {
            LOGE("Renderer: %s could not be started, back to %s", app::RendererName(want), app::RendererName(was));
            inner_.reset();
            inner_ = CreateRenderer(was);
            if (!inner_->Init(width_, height_)) LOGE("Renderer: %s could not be started again", app::RendererName(was));
            want = was;
            app::Get().renderer = was;
            app::Save();
        }
        renderer_ = want;
        Restarted();
    }

    // the first renderer in order that starts, skip aside, and none an extension rules out; the settings keep it
    bool StartOther(app::Renderer skip) {
        for (app::Renderer r : {app::Renderer::D3D12, app::Renderer::D3D11, app::Renderer::Vulkan}) {
            if (r == skip || Renderer(r) != r) continue;
            inner_.reset();
            inner_ = CreateRenderer(r);
            if (!inner_->Init(width_, height_)) {
                LOGE("Renderer: %s could not be started", app::RendererName(r));
                continue;
            }
            LOGR("Renderer: %s in place of %s", app::RendererName(r), app::RendererName(skip));
            renderer_ = r;
            app::Get().renderer = r;
            app::Save();
            return true;
        }
        return false;
    }

    // the same renderer again only when none of the others starts
    void Recover() {
        app::Renderer lost = renderer_;
        LOGE("Renderer: %s lost the GPU", app::RendererName(lost));
        Quiet();
        if (!StartOther(lost)) {
            inner_.reset();
            inner_ = CreateRenderer(lost);
            if (!inner_->Init(width_, height_)) LOGE("Renderer: %s could not be started again", app::RendererName(lost));
        }
        Restarted();
    }

    // the new renderer starts without the old one's targets: nothing it holds is newer than guest memory
    void Restarted() {
        inner_presents_ = gpu_presents_ = 0;
        for (auto& n : shown_) n = 0;
        if (!ramp_.empty()) inner_->SetGamma(ramp_.data());
        written_.clear();
        read_.clear();
    }

    // waits until the render thread has done everything and shows nothing more on its own before the next present
    void Quiet() {
        cur_->cmds.push_back(Cmd{Op::Quiet});
        Wait(Submit(), WaitFor::Flush, nullptr);
    }

    Batch* NewBatch() {
        Batch* b;
        {
            std::lock_guard lock(m_);
            if (free_.empty()) {
                b = new Batch;
            } else {
                b = free_.back();
                free_.pop_back();
            }
        }
        b->id = ++next_id_;
        return b;
    }

    uint32_t Put(const void* p, size_t n) {
        size_t at = (cur_->bytes.size() + 3) & ~size_t(3);
        cur_->bytes.resize(at + n);
        std::memcpy(cur_->bytes.data() + at, p, n);
        return uint32_t(at);
    }

    void ReadBack(uint32_t data, bool late) {
        // only surfaces the GPU wrote since the last read-back hold anything newer than guest memory
        if (!written_.erase(data)) return;
        read_.insert(data);
        if (g_calls) g_calls.Add("wait for what was drawn to %08X", data);
        (late ? g_perf_sync_late : g_perf_sync_block)++;
        if (diag::Perf() && logged_.insert(uint64_t(data) << 1 | (late ? 1 : 0)).second)
            LOGI("render thread: read-back of %08X for %s", data, late ? "a NOOVERWRITE lock without a finished copy" : "a lock / BlockOnResource");
        Cmd c{Op::Sync};
        c.a = data;
        cur_->cmds.push_back(c);
        Wait(Submit(), WaitFor::ReadBack, "read-back");
    }

    // bytes the render thread reads through a guest address, in the header ring
    uint32_t Scratch(const void* p, uint32_t n) {
        uint32_t size = (n + kHeaderSlot - 1) & ~(kHeaderSlot - 1);
        if (ring_pos_ % kHeaderRing + size > kHeaderRing) ring_pos_ += kHeaderRing - ring_pos_ % kHeaderRing;
        uint32_t at = ring_ + uint32_t(ring_pos_ % kHeaderRing);
        ring_pos_ += size;
        std::memcpy(kernel::HostPtr(at), p, n);
        return at;
    }

    // A header as it is now. The console's push buffer takes a texture's format and address, and a surface's or vertex
    // buffer's address, when they are set; the title points the same header elsewhere before the GPU gets there.
    uint32_t Header(uint32_t header) {
        if (!header || !ring_) return header;
        // vertex buffer, index buffer and palette headers are 12 bytes: reading 20 can run off the end of the heap
        const uint32_t type = kernel::R32(header) & 0x70000;  // 0 vertex, 0x10000 index, 0x30000 palette
        uint8_t now[kHeaderBytes] = {};
        std::memcpy(now, kernel::HostPtr(header), type < 0x20000 || type == 0x30000 ? 12 : kHeaderBytes);
        Recent<HeaderCopy>& r = recent_headers_[(header >> 3) & 63];
        HeaderCopy& c = r.key == header ? *r.value : headers_[header];
        r = {header, &c};
        if (c.made && !std::memcmp(c.bytes, now, kHeaderBytes) && ring_pos_ - c.made < kHeaderRing / 2) return c.at;
        c.at = Scratch(now, kHeaderBytes);
        c.made = ring_pos_;
        std::memcpy(c.bytes, now, kHeaderBytes);
        return c.at;
    }

    struct Refilled {
        uint64_t frame = 0;                          // of its last copy, 0 for none
        uint32_t from = 0, at = 0, bytes = 0, header = 0;  // copied from and to, and the header of the copy
    };

    // copied_: for each stream of the draw that is of a refilled buffer, a header of its vertices as they are now
    void CopyRefilled(const State& s, uint32_t start, uint32_t count, const uint8_t* indices) {
        uint64_t end = 0;  // of the vertices the draw reads
        for (size_t i = 0; i < s.streams.size(); i++) {
            const State::Stream& st = s.streams[i];
            if (!st.vb || !st.stride) continue;
            auto it = refilled_.find(st.vb);
            if (it == refilled_.end()) continue;
            if (!end) {
                if (indices && count > kMostCopiedIndices) return;
                for (uint32_t k = 0; indices && k < count; k++) {
                    uint16_t v;
                    std::memcpy(&v, indices + size_t(k) * 2, 2);
                    end = std::max<uint64_t>(end, uint64_t(v) + s.base_vertex + 1);
                }
                if (!indices) end = uint64_t(start) + count;
            }
            copied_[i] = CopyOf(it->second, st, end);
        }
    }

    uint32_t CopyOf(Refilled& r, const State::Stream& st, uint64_t end) {
        uint32_t head[3];  // a vertex buffer's header
        std::memcpy(head, kernel::HostPtr(st.vb), sizeof(head));
        if ((head[0] & 0x70000) || !copies_ || end > kMostCopied || st.offset > kMostCopied) return 0;
        uint32_t bytes = uint32_t(st.offset + end * st.stride);
        uint32_t from = mem::VirtualFromPhysical(head[1]);
        if (!bytes || bytes > kMostCopied || uint64_t(from) + bytes > 0x100000000ull) return 0;
        for (uint32_t p = from & ~0xFFFu; p < from + bytes; p += 0x1000)
            if (!mem::IsCommitted(p)) return 0;
        const void* now = kernel::HostPtr(from);
        // several draws and passes of the same vertices find them in one place
        if (r.frame == copied_frame_ && r.from == from && bytes <= r.bytes && !std::memcmp(kernel::HostPtr(r.at), now, bytes))
            return r.header;
        uint32_t size = (bytes + 63) & ~63u;
        if (copied_bytes_ + size > kCopyRing / 4) return 0;
        if (copies_pos_ + size > kCopyRing) copies_pos_ = 0;
        uint32_t at = copies_ + copies_pos_;
        copies_pos_ += size;
        copied_bytes_ += size;
        std::memcpy(kernel::HostPtr(at), now, bytes);
        head[1] = at;
        r = {copied_frame_, from, at, bytes, Scratch(head, sizeof(head))};
        return r.header;
    }

    // a field of the render thread's State, when it differs from what was sent
    void Delta(const void* field, const void* value, size_t n) {
        uint8_t* sent = reinterpret_cast<uint8_t*>(&sent_) + At(sent_, field);
        if (Same(sent, static_cast<const uint8_t*>(value), n)) return;
        std::memcpy(sent, value, n);
        uint32_t head[2] = {uint32_t(At(sent_, field)), uint32_t(n)};
        size_t at = cur_->bytes.size();
        cur_->bytes.resize(at + 8 + n);
        std::memcpy(cur_->bytes.data() + at, head, 8);
        std::memcpy(cur_->bytes.data() + at + 8, value, n);
    }

    void DeltaRange(const Range& r, const uint8_t* now) {
        for (size_t off = r.off, end = r.off + r.len; off < end; off += 64)
            Delta(reinterpret_cast<const uint8_t*>(&sent_) + off, now + off, std::min<size_t>(64, end - off));
    }

    // simple whole, or only the pieces the title marked when its Direct3D layer marks every write
    void SendSimple(const State& s) {
        static_assert(sizeof(State::simple) == sizeof(g_simple_dirty) * 8 * kSimplePiece * sizeof(uint32_t));
        if (!g_simple_tracked) {
            DeltaRange({At(s, &s.simple), sizeof(s.simple)}, reinterpret_cast<const uint8_t*>(&s));
            return;
        }
        for (size_t w = 0; w < g_simple_dirty.size(); w++) {
            for (uint64_t bits = g_simple_dirty[w]; bits; bits &= bits - 1) {
                size_t first = (w * 64 + size_t(std::countr_zero(bits))) * kSimplePiece;
                Delta(&sent_.simple[first], &s.simple[first], kSimplePiece * sizeof(uint32_t));
            }
            g_simple_dirty[w] = 0;
        }
    }

    // what changed since the last command, in 64 byte pieces
    void SendState(const State& s) {
        const uint8_t* now = reinterpret_cast<const uint8_t*>(&s);
        Cmd c{Op::State};
        size_t first = cur_->bytes.size();
        SendSimple(s);
        for (const Range& r : ranges_) DeltaRange(r, now);
        std::array<uint32_t, 4> textures;
        for (size_t i = 0; i < 4; i++) textures[i] = Header(s.textures[i]);
        Delta(&sent_.textures, &textures, sizeof(textures));
        std::array<uint32_t, 4> palettes;
        for (size_t i = 0; i < 4; i++) palettes[i] = Header(s.palettes[i]);
        Delta(&sent_.palettes, &palettes, sizeof(palettes));
        auto streams = s.streams;
        for (size_t i = 0; i < streams.size(); i++) {
            if (copied_[i]) streams[i].from = refilled_.find(streams[i].vb)->second.from;
            streams[i].vb = copied_[i] ? copied_[i] : Header(streams[i].vb);
        }
        Delta(&sent_.streams, &streams, sizeof(streams));
        Surface rt = s.rt, zs = s.zs;
        rt.header = Header(rt.header);
        zs.header = Header(zs.header);
        Delta(&sent_.rt, &rt, sizeof(rt));
        Delta(&sent_.zs, &zs, sizeof(zs));
        if (s.vs.get() != sent_.vs.get()) {
            sent_.vs = s.vs;
            c.vs = int32_t(cur_->vs.size());
            cur_->vs.push_back(s.vs);
        }
        if (s.ps.get() != sent_.ps.get()) {
            sent_.ps = s.ps;
            c.ps = int32_t(cur_->ps.size());
            cur_->ps.push_back(s.ps);
        }
        if (cur_->bytes.size() == first && c.vs < 0 && c.ps < 0) return;
        c.data = uint32_t(first);
        c.size = uint32_t(cur_->bytes.size() - first);
        cur_->cmds.push_back(c);
    }

    // resources by guest header: the batch that last read them
    void Use(uint32_t header) {
        if (!header) return;
        Recent<uint64_t>& r = recent_uses_[(header >> 3) & 63];
        if (r.key != header) r = {header, &last_use_[header]};
        *r.value = cur_->id;
    }
    void Written(const Surface& s) {
        if (s.header) written_.insert(mem::VirtualFromPhysical(s.data));
    }

    uint64_t Submit() {
        uint64_t id = cur_->id;
        {
            std::lock_guard lock(m_);
            queue_.push_back(cur_);
        }
        cv_.notify_one();
        cur_ = NewBatch();
        return id;
    }

    void Wait(uint64_t id, WaitFor kind, const char* why) {
        if (!id || done_.load() >= id) return;
        if (id >= cur_->id) id = Submit();
        auto t = Clock::now();
        {
            std::unique_lock lock(m_);
            done_cv_.wait(lock, [&] { return done_.load() >= id; });
        }
        uint64_t ns = Ns(t);
        title_waited_ += ns;
        g_perf_wait_ns += ns;
        g_perf_wait_kind_ns[size_t(kind)] += ns;
        if (why) {
            g_perf_waits++;
            if (diag::Perf()) LOG_FIRST(32, "render thread: the title waited %.2f ms for a %s", ns / 1e6, why);
        }
    }

    void Run() {
        using SetDescription = HRESULT(WINAPI*)(HANDLE, PCWSTR);
        if (auto set = reinterpret_cast<SetDescription>(
                reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription"))))
            set(GetCurrentThread(), L"render");
        for (;;) {
            Batch* b = nullptr;
            {
                std::unique_lock lock(m_);
                auto ready = [&] { return stop_ || !queue_.empty(); };
                if (playing_) cv_.wait_until(lock, Begins() - kWakeEarly, ready);
                else cv_.wait(lock, ready);
                if (!queue_.empty()) {
                    b = queue_.front();
                    queue_.pop_front();
                } else if (stop_) {
                    break;
                }
            }
            if (!b) {
                if (Due(true)) Play();
                else std::this_thread::yield();
                continue;
            }
            bool kept = keep_;
            if (kept) tape_.batches.push_back(b);
            auto began = Clock::now();
            other_ = {};
            for (const Cmd& c : b->cmds) {
                if (Due() && TitleHadTurn(Clock::now() - began - other_)) {
                    Play();
                    turn_ = work_ + (Clock::now() - began - other_);
                }
                Execute(*b, c);
            }
            work_ += Clock::now() - began - other_;
            uint64_t id = b->id;
            if (!kept) retired_.push_back(b);
            // nothing presented for a long while
            if (keep_ && tape_.batches.size() > kTapeBatches) StopKeeping();
            for (Batch* old : retired_) {
                old->cmds.clear();
                old->bytes.clear();
                old->vs.clear();
                old->ps.clear();
            }
            {
                std::lock_guard lock(m_);
                free_.insert(free_.end(), retired_.begin(), retired_.end());
                done_.store(id);
            }
            retired_.clear();
            done_cv_.notify_all();
        }
        std::lock_guard lock(m_);
        exited_ = true;
        done_cv_.notify_all();
    }

    // Pictures between the title's frames (RenderHooks::ReplayRate)

    // the frame's batches stay with the tape. They are done for the title all the same: the hooks keep the vertices
    struct Tape {
        State start;  // the state its first command found
        std::vector<Batch*> batches;
        Surface front;
    };

    void Retire(Tape& t) {
        retired_.insert(retired_.end(), t.batches.begin(), t.batches.end());
        t.batches.clear();
    }

    void StopKeeping() {
        keep_ = playing_ = false;
        Retire(tape_);
        Retire(played_);
    }

    void PresentInner(const Surface& front) {
        auto began = Clock::now();
        inner_->Present(front);
        inner_presents_++;
        auto took = Clock::now() - began;
        pace_.present += took;
        pace_.longest = std::max(pace_.longest, took);
        pace_.pictures++;
    }

    // the title's present
    void PresentFrame(const Cmd& c) {
        auto began = Clock::now();
        g_title_frames++;
        title_cost_ += (std::min<Clock::duration>(work_, kLongestFrame) - title_cost_) / 8;
        work_ = turn_ = {};
        // F3 saves whole frames as the title made them
        if (c.a) capturing_ = 3;
        else if (capturing_) capturing_--;
        float rate = g_render_hooks ? g_render_hooks->ReplayRate() : 0;
        eyes_ = g_render_hooks ? g_render_hooks->Eyes() : 1;
        if (capturing_ || g_capture) {
            rate = 0;
            eyes_ = 1;
        }
        std::chrono::nanoseconds waited(title_waited_.exchange(0));
        pace_.waited += waited;
        bool holds = rate > 0 && g_render_hooks->Holds() != RenderHooks::Hold::No;
        if (!holds && HeldOff(waited, rate > 0)) rate = 0;
        bool keep = rate > 0 || eyes_ > 1, kept = keep_ && keep;
        if (kept) {
            if (playing_ && !played_shown_) ShowOwn();
            played_shown_ = false;
            Retire(played_);
            std::swap(tape_, played_);
            played_.front = c.s1;
            g_shown_aspect = c.f;
            replays_ = g_render_hooks->FrameKept(c.s1);
            if (rate > 0) {
                Schedule(rate);
            } else {
                ShowOwn();
                playing_ = false;
                frame_start_ = Clock::now();
            }
        } else {
            StopKeeping();
            g_shown_aspect = c.f;
            if (c.a) g_capture = true;
            PresentInner(c.s1);
            if (c.a) g_capture = false;  // a renderer already capturing leaves it
            frame_start_ = Clock::now();
        }
        shown_[presents_done_++ % shown_.size()] = inner_presents_;
        other_ += Clock::now() - began;
        if (!keep) return;
        keep_ = true;
        tape_.start = state_;
        draws_ = 0;
    }

    // Replays must not slow the title down: where it often is late for having waited for a frame to be drawn, there are
    // none for a while, longer each time it comes to that again. A wait it has the time for is no harm
    bool HeldOff(Clock::duration waited, bool wanted) {
        auto now = Clock::now();
        if (!wanted) {
            late_ = 0;
            hold_ = kShortestHold;
            held_until_ = {};
            return false;
        }
        // a stage being loaded, and its first frames with all there is to make, tell nothing of the time there will be
        if (now - std::exchange(judged_, now) > kLongestFrame) judge_from_ = now + kSettles;
        if (now < held_until_) return true;
        if (now < judge_from_) {
            late_ = 0;
            return false;
        }
        if (held_until_ != Clock::time_point{} && now > held_until_ + 4 * hold_) hold_ = kShortestHold;
        late_ += ((waited > kLate && app::TitleBehind() ? 1.0f : 0.0f) - late_) / 32;
        if (late_ < 0.25f) return false;
        // fewer of them may do
        if (playing_ && stride_ < MostStride()) {
            late_ = 0;
            missed_ = 1;
            return false;
        }
        LOGI("replays: the title waits for its drawing, none for %lld s",
             (long long)std::chrono::duration_cast<std::chrono::seconds>(hold_).count());
        late_ = 0;
        held_until_ = now + hold_;
        hold_ = std::min(hold_ * 2, kLongestHold);
        return true;
    }

    // when the frame just kept plays: from the first picture that can still be begun on, for as long as the title's frames
    // are apart. Both follow the title's presents slowly, so their jitter does not show
    void Schedule(float rate) {
        auto now = Clock::now();
        ReadDisplay(rate);
        Seconds apart = now - last_kept_;
        last_kept_ = now;
        if (apart > kShortestFrame && apart < kLongestFrame) {
            // the title goes at another rate: not one long frame, nor short ones after it
            other_rate_ = std::abs(apart / period_ - 1) > 0.3 ? other_rate_ + 1 : 0;
            other_period_ += (apart - other_period_) / std::max(other_rate_, 1);
            if (other_rate_ >= 8) {
                period_ = other_period_;
                other_rate_ = 0;
            }
        }
        auto ideal = frame_start_ + Ticks(period_);
        Seconds late = now + (slot_ - Begins()) + kCushion - ideal;
        if (std::abs(late.count()) > period_.count() / 2) {
            ideal += Ticks(late);
        } else {
            ideal += Ticks(late * 0.05);
            period_ += late * 0.001;
        }
        frame_start_ = ideal;
        if (slot_ < now) slot_ = OnDisplay(now + step_ / 2 + replay_cost_);
        playing_ = true;
        // replays get what the title's own drawing leaves of a frame's time, and what the frame before left of its own:
        // some have a picture more than others
        auto room = Ticks(Even()) - title_cost_ - kSpare;
        ReadGpu();
        SetStride(room);
        budget_ = std::clamp(budget_, -replay_cost_, replay_cost_) + room;
        if (budget_ < replay_cost_) {
            replays_ = false;
            replay_cost_ -= replay_cost_ / 64;  // to be tried again
        }
        LogPace();
    }

    // What a picture is for the GPU, where the renderer tells: over what all of them took, the title's own frames too
    void ReadGpu() {
        gpu_frames_++;
        if (gpu_frames_ < kGpuFrames) return;
        double ms = inner_->GpuTime();
        uint32_t drawn = gpu_frames_ + uint32_t(inner_presents_ - gpu_presents_);
        gpu_cost_ = Seconds(ms / 1000 / drawn);
        pace_.gpu += ms;
        gpu_presents_ = inner_presents_;
        gpu_frames_ = 0;
    }

    // The display's times: its own where they are known, else as many a second as its mode has, from any time on
    void ReadDisplay(float rate) {
        bool vsync = app::Get().vsync;
        DisplayTimes d = vsync ? GetDisplayTimes() : DisplayTimes{};
        if (d.known && std::abs(d.apart.count() * rate - 1) < 0.05) {
            display_at_ = d.at;
            display_apart_ = d.apart;
        } else {
            d.known = false;
            display_apart_ = Seconds(1.0 / rate);
        }
        display_known_ = d.known;
        vsync_ = vsync;
        step_ = Ticks(display_apart_);
    }

    // the display's time nearest to t
    Clock::time_point OnDisplay(Clock::time_point t) const {
        Seconds since = t - display_at_;
        return display_at_ + Ticks(display_apart_ * std::round(since / display_apart_));
    }

    // With vsync a picture is up from the display's next time on after its present, one for each: that of slot_ is presented
    // right after the time before, which leaves the GPU all of what is between them
    Clock::time_point PresentsAt() const { return vsync_ ? slot_ - step_ + std::min<Clock::duration>(kAfter, step_ / 4) : slot_; }
    Clock::time_point Begins() const { return PresentsAt() - replay_cost_; }

    // A picture has been presented for slot_. One too late for it is up a time later, and with vsync so are those after it:
    // the motion stays even, and the next late one has the time to spare. Only when they get further behind is one left out
    void Presented(Clock::time_point at) {
        auto next = OnDisplay(at + step_ / 2);
        if (vsync_ && stride_ == 1) next = std::max(next, OnDisplay(up_ + step_));
        up_ = next;
        int behind = std::max(int(std::lround(Seconds(up_ - slot_) / display_apart_)), 0);
        if (behind > behind_) {
            pace_.late++;
            left_out_ = true;
        }
        behind_ = behind;
    }

    // a line in the log now and then: what the pictures came to
    void LogPace() {
        auto now = Clock::now();
        if (pace_.since == Clock::time_point{} || now - pace_.since > 2 * kLogEvery) pace_ = {now};
        if (now - pace_.since < kLogEvery) return;
        using Ms = std::chrono::duration<double, std::milli>;
        double gpu = pace_.gpu;
        char busy[32] = "";
        if (gpu > 0) std::snprintf(busy, sizeof(busy), ", GPU %.0f%% busy", gpu / Ms(now - pace_.since).count() * 100);
        LOGI("replays: %.1f pictures a second, one for every %u of the display's %.2f (%s), %u late, %u left out, %.1f ms each, "
             "%.1f for the GPU, the title's drawing %.1f of %.1f, presents %.2f, longest %.1f, the title waited %.1f, missed %.2f, "
             "calm %u of %u%s",
             pace_.pictures / Seconds(now - pace_.since).count(), stride_, 1 / display_apart_.count(),
             display_known_ ? "measured" : "by its mode", pace_.late, pace_.left_out, Ms(replay_cost_).count(), Ms(gpu_cost_).count(),
             Ms(title_cost_).count(), Ms(period_).count(), Ms(pace_.present).count() / std::max(pace_.pictures, 1u),
             Ms(pace_.longest).count(), Ms(pace_.waited) / (now - pace_.since) * period_ / Ms(1), missed_, calm_, calm_wanted_, busy);
        pace_ = {now};
    }

    uint32_t MostStride() const { return std::max(uint32_t(period_ * 0.9 / step_), 1u); }

    // Where there is no time for a picture at each of the display's times, there is one at every second or third: a few
    // left out here and there are seen as jitter. So too where they are left out for longer than the costs tell of (the
    // GPU's). Back to more only once there has been time to spare for a while, longer each time that was too soon
    // The GPU's time has its waits for the display in it where there is a picture for each of its times, twice what the
    // drawing takes: it tells whether there is time for more, but for fewer the title has to come late too
    void SetStride(Clock::duration room) {
        bool held_up = late_ > kHeldUp;
        auto fits = [&](uint32_t n, double part) {
            double pictures = Even() / Seconds(step_ * n);
            return Seconds(replay_cost_).count() * pictures <= Seconds(room).count() * part &&
                   ((n >= stride_ && !held_up) || gpu_cost_ * (n < stride_ ? kBusier : 1.0) * (pictures + 1) <= Even() * kGpuPart * part);
        };
        // still more than one for each of the title's frames, or its own pictures come between
        uint32_t most = MostStride(), n = 1, was = stride_;
        while (n < most && !fits(n, 1)) n++;
        // a few long frames are over before it would tell
        tight_ = n > stride_ ? tight_ + 1 : 0;
        if (tight_ < kTightFrames) n = std::min(n, stride_);
        missed_ += ((std::exchange(left_out_, false) ? 1.0f : 0.0f) - missed_) / 32;
        float missed = missed_;
        if (missed_ > kMissed && stride_ < most) n = std::max(n, stride_ + 1);
        if (stride_ > most) stride_ = most;
        since_ = std::min(since_ + 1, kLongestCalm);
        if (n > stride_) {
            if (since_ < 2 * kCalmFrames) calm_wanted_ = std::min(calm_wanted_ * 2, kLongestCalm);
            stride_ = n;
            calm_ = 0;
            missed_ = 0;
        } else if (n < stride_ && fits(stride_ - 1, 0.95) && missed_ < kMissed / 2) {
            if (++calm_ > calm_wanted_) {
                stride_--;
                calm_ = since_ = 0;
                missed_ = 0;
            }
        } else {
            calm_ -= calm_ / 8;  // one late picture is not all of it over again
        }
        if (stride_ == 1 && since_ == kLongestCalm) calm_wanted_ = kCalmFrames;
        using Ms = std::chrono::duration<double, std::milli>;
        if (stride_ != was) {
            LOG_FIRST(64, "replays: one for every %u of the display's times: %.1f ms each, %.1f for the GPU, the title's drawing %.1f "
                      "of %.1f, late %.2f, missed %.2f",
                      stride_, Ms(replay_cost_).count(), Ms(gpu_cost_).count(), Ms(title_cost_).count(), Ms(period_).count(),
                      late_, missed);
        }
    }

    // the title's own frames come first: nothing between them while it waits for one to be drawn. idle: none is left to
    // draw, it waits for the GPU
    bool Due(bool idle = false) const {
        return playing_ && (idle || !title_waits_ || stride_ == 1) && Clock::now() >= Begins();
    }

    // Where the pictures take all the time there is, one is always due: the title's drawing still gets its part of the time
    // between two of them, or the game would go slowly
    bool TitleHadTurn(Clock::duration batch) const {
        return work_ + batch - turn_ >= Ticks(title_cost_ * (Seconds(step_ * stride_) / Even()));
    }

    // the title's frame as long as it should be: what there is time for is not to grow as the title falls behind
    Seconds Even() const {
        Seconds asked = app::TitlePeriod();
        return asked.count() > 0 ? std::min(period_, asked) : period_;
    }

    // shows the picture for the display's next time
    void Play() {
        RenderHooks::Hold hold = g_render_hooks->Holds();
        if (hold == RenderHooks::Hold::Now) return PlayHeld();
        double t = Seconds(slot_ - frame_start_) / period_;
        auto began = Clock::now();
        if (!replays_ || t > 1 + kBeyond || std::abs(t - 1) < 0.02) {
            // the title's own picture, unless one is up that is as good
            while (replays_ && Clock::now() < PresentsAt()) std::this_thread::yield();
            if (!played_shown_ || (hold == RenderHooks::Hold::No && shown_at_ != 1)) ShowOwn();
            shown_at_ = 1;
            // its next frame is late, or not to be waited for with pictures. Goes on to see a hold begin
            playing_ = hold != RenderHooks::Hold::No || (replays_ && t < 1 + kBeyond);
            played_shown_ = true;
        } else if (budget_ <= Clock::duration::zero()) {
            left_out_ = true;
            pace_.left_out++;
        } else {
            shown_at_ = std::max(t, -kBeyond);
            Clock::duration cost = Show(float(shown_at_), PresentsAt());
            budget_ -= cost;
            replay_cost_ += (std::min<Clock::duration>(cost, kLongestFrame) - replay_cost_) / 8;
            played_shown_ = true;
        }
        slot_ = OnDisplay(slot_ + step_ * stride_);
        // without vsync a picture is up at once, and times there is no longer a picture to be had for are left out
        auto now = Clock::now();
        if (now > slot_ + (vsync_ ? step_ : Clock::duration::zero()) * kMostBehind) {
            slot_ = OnDisplay(now + step_ / 2 + replay_cost_);
            left_out_ = true;
            pace_.left_out++;
        } else if (behind_ > kMostBehind) {
            slot_ = OnDisplay(slot_ + step_ * (behind_ - 1));
            behind_ = 1;  // or, with no picture presented next, this comes again and again
            left_out_ = true;
            pace_.left_out++;
        }
        other_ += Clock::now() - began;
    }

    // the title is stopped: this thread has nothing else to do
    void PlayHeld() {
        auto began = Clock::now();
        Show(1, slot_);
        slot_ = std::max(slot_ + step_, Clock::now());
        other_ += Clock::now() - began;
    }

    // the kept frame at t, for each eye, on screen when it is time; what drawing it took
    Clock::duration Show(float t, Clock::time_point when) {
        auto began = Clock::now();
        for (uint32_t eye = 0; eye < eyes_; eye++) {
            g_render_hooks->BeginReplay(t, eye);
            Replay();
            if (eye + 1 == eyes_) break;
            replay_state_.rt = played_.front;
            inner_->Command(replay_state_, kCommandEyeDrawn, nullptr, 0);
        }
        auto cost = Clock::now() - began;
        while (Clock::now() < when) std::this_thread::yield();
        auto at = Clock::now();
        PresentInner(played_.front);
        Presented(at);
        g_render_hooks->EndReplay();
        return cost;
    }

    // the kept frame as the title made it, but for the eyes
    void ShowOwn() {
        if (eyes_ > 1) Show(1, {});
        else {
            auto at = Clock::now();
            PresentInner(played_.front);
            Presented(at);
        }
    }

    // the kept frame's draws, clears and hooks' commands. What moves data to and from the title's memory was done the first time
    void Replay() {
        replay_state_ = played_.start;
        uint32_t draw = 0;
        g_replaying = true;
        for (const Batch* b : played_.batches) {
            for (const Cmd& c : b->cmds) {
                const uint8_t* data = b->bytes.data() + c.data;
                if (c.op == Op::State) {
                    ApplyState(replay_state_, *b, c);
                    replay_state_.simple[kMCountEnable >> 2] = 0;  // the visibility test under way is the title's
                } else if (c.op == Op::Draw) {
                    g_render_hooks->ReplayDraw(draw++, replay_state_);
                    inner_->Draw(replay_state_, c.a, c.b, c.c, c.d ? data : nullptr);
                    g_render_hooks->DrawReplayed(replay_state_);
                } else if (c.op == Op::Clear) {
                    inner_->Clear(replay_state_, c.a, c.size ? data : nullptr, c.b, c.c, c.f, c.d);
                } else if (c.op == Op::Command) {
                    inner_->Command(replay_state_, c.a, reinterpret_cast<const float*>(data), c.b);
                }
            }
        }
        g_replaying = false;
    }

    static void ApplyState(State& state, const Batch& b, const Cmd& c) {
        const uint8_t* data = b.bytes.data() + c.data;
        uint8_t* s = reinterpret_cast<uint8_t*>(&state);
        for (const uint8_t* p = data; p < data + c.size;) {
            uint32_t head[2];
            std::memcpy(head, p, 8);
            std::memcpy(s + head[0], p + 8, head[1]);
            p += 8 + head[1];
        }
        if (c.vs >= 0) state.vs = b.vs[size_t(c.vs)];
        if (c.ps >= 0) state.ps = b.ps[size_t(c.ps)];
    }

    void Execute(const Batch& b, const Cmd& c) {
        const uint8_t* data = b.bytes.data() + c.data;
        switch (c.op) {
            case Op::State: ApplyState(state_, b, c); break;
            case Op::Draw:
                if (keep_) g_render_hooks->KeepDraw(draws_++, state_);
                inner_->Draw(state_, c.a, c.b, c.c, c.d ? data : nullptr);
                if (keep_) g_render_hooks->DrawKept();
                break;
            case Op::Clear: inner_->Clear(state_, c.a, c.size ? data : nullptr, c.b, c.c, c.f, c.d); break;
            case Op::Copy: inner_->Copy(c.s1, c.s2, c.a, c.b, c.c, c.f, c.g); break;
            case Op::Present: PresentFrame(c); break;
            case Op::Quiet: StopKeeping(); break;
            case Op::Sync: inner_->Sync(c.a, 0); break;
            case Op::RecordLate: inner_->RecordLate(c.a); break;
            case Op::Flush: inner_->Flush(); break;
            case Op::Gamma: inner_->SetGamma(data); break;
            case Op::ClearReport: inner_->ClearReport(); break;
            case Op::GetReport: inner_->GetReport(c.a); break;
            case Op::Command: inner_->Command(state_, c.a, reinterpret_cast<const float*>(data), c.b); break;
        }
    }

    std::unique_ptr<Backend> inner_;
    bool live_;
    app::Renderer renderer_;
    uint32_t width_ = 0, height_ = 0;  // the guest size Init had, for a renderer swapped in
    std::vector<Range> ranges_;

    // the title's thread
    struct HeaderCopy {
        uint32_t at = 0;
        uint64_t made = 0;  // ring_pos_ after it was written
        uint8_t bytes[kHeaderBytes];
    };
    std::unordered_map<uint32_t, HeaderCopy> headers_;
    std::vector<uint8_t> ramp_;  // the game's last gamma ramp, given again to a swapped in renderer
    // the last few lookups, in front of the maps (their elements stay put)
    template <typename T>
    struct Recent {
        uint32_t key = 0;
        T* value = nullptr;
    };
    std::array<Recent<HeaderCopy>, 64> recent_headers_{};
    std::array<Recent<uint64_t>, 64> recent_uses_{};
    std::unordered_map<uint32_t, Refilled> refilled_;  // by header: those the title has waited for
    std::array<uint32_t, 16> copied_{};                // CopyRefilled's, for the draw under way
    uint32_t copies_ = 0, copies_pos_ = 0, copied_bytes_ = 0;
    uint64_t copied_frame_ = 1;
    uint32_t ring_ = 0;
    uint64_t ring_pos_ = 0;
    Batch* cur_ = nullptr;
    State sent_;  // the state as the render thread will have it
    std::unordered_map<uint32_t, uint64_t> last_use_;
    std::unordered_set<uint32_t> written_;  // surfaces drawn since their last read-back, by data address
    std::unordered_set<uint32_t> read_;     // surfaces read back at least once
    std::unordered_set<uint64_t> logged_;   // perf diagnostic: read-backs named once, by address and kind
    uint64_t next_id_ = 0, last_present_ = 0;
    uint64_t presents_ = 0;

    // inner_'s presents once each of the title's last ones was done, 0 for none
    std::array<std::atomic<uint64_t>, 4> shown_{};
    std::atomic<bool> title_waits_{false};  // in Present, for the frame before to be done
    std::atomic<uint64_t> title_waited_{0};  // ns, since the last one was

    // the render thread
    State state_;
    uint64_t presents_done_ = 0, inner_presents_ = 0;
    static constexpr std::chrono::milliseconds kShortestFrame{8}, kLongestFrame{100}, kCushion{2}, kWakeEarly{2},
        kSpare{1}, kAfter{1};
    static constexpr std::chrono::seconds kLogEvery{10};
    static constexpr double kBeyond = 0.25;  // of a frame, before and after it: what the hooks go on for
    static constexpr int kMostBehind = 2;    // of the display's times
    static constexpr uint32_t kCalmFrames = 60, kTightFrames = 8, kLongestCalm = 900;
    static constexpr float kMissed = 0.25f;  // of the title's frames with a late picture: too many are asked for
    static constexpr uint32_t kGpuFrames = 15;     // of the title's, for each reading of the GPU's time
    static constexpr double kGpuPart = 0.94;       // of its time at most: past that pictures wait for it
    // What a picture takes with one more at each of the title's frames, of what it takes now: with less to do the GPU
    // slows its clock, and the title's own frames are more of the mean. Measured 0.75 to 0.85
    static constexpr double kBusier = 0.8;
    static constexpr size_t kTapeBatches = 4096;
    static constexpr std::chrono::milliseconds kLate{2};
    static constexpr Clock::duration kShortestHold = std::chrono::seconds(4), kLongestHold = std::chrono::seconds(64);
    static constexpr float kHeldUp = 0.05f;
    float late_ = 0;  // how much of the title's frames
    Clock::duration hold_ = kShortestHold;
    Clock::time_point held_until_{};
    static constexpr std::chrono::seconds kSettles{2};
    Clock::time_point judged_{}, judge_from_{};  // the title's last frame, and from when on they count
    bool keep_ = false;     // the frame under way goes to tape_
    bool playing_ = false;  // played_ has pictures left to show
    bool replays_ = false;  // and the hooks can make them
    bool played_shown_ = false;  // one of them has been
    double shown_at_ = 1;        // the time it was for
    int capturing_ = 0;     // presents left that show the title's own frames
    Tape tape_, played_;
    std::vector<Batch*> retired_;  // to be freed once no command of theirs runs
    State replay_state_;
    uint32_t draws_ = 0;
    uint32_t eyes_ = 1;  // of the pictures shown
    Clock::time_point last_kept_, frame_start_, slot_;  // slot_: the display's next time
    std::chrono::duration<double> period_{1.0 / 60};
    Clock::duration step_{}, replay_cost_{};
    uint32_t stride_ = 1;  // a picture at every how many of the display's times
    uint32_t tight_ = 0;  // frames in a row with no time for as many as there are
    uint32_t calm_ = 0, calm_wanted_ = kCalmFrames;  // frames with time for more, and how many it takes
    uint32_t since_ = kLongestCalm;  // frames since there were more
    bool left_out_ = false;          // one of the display's times, in this frame, or missed
    float missed_ = 0;               // how much of the frames had one
    bool vsync_ = false, display_known_ = false;
    Clock::time_point display_at_{};  // one of the display's times
    Seconds display_apart_{1.0 / 60};
    Clock::time_point up_{};  // from when on the last picture is up, as far as this thread can tell
    int behind_ = 0;          // how many of the display's times after its own
    int other_rate_ = 0;      // the title's last frames that were not period_ apart, and what they were on average
    Seconds other_period_{};
    struct Pace {
        Clock::time_point since{};
        uint32_t pictures = 0, late = 0, left_out = 0;
        Clock::duration present{}, longest{}, waited{};
        double gpu = 0;  // ms
    } pace_;
    Clock::duration work_{}, other_{};  // this frame's drawing, and what this batch did besides
    Clock::duration turn_{};            // of work_, what was done when the last picture was shown
    Seconds gpu_cost_{};                // 0 when not known
    uint32_t gpu_frames_ = 0;
    uint64_t gpu_presents_ = 0;
    Clock::duration title_cost_{}, budget_{};

    std::mutex m_;
    std::condition_variable cv_, done_cv_;
    std::deque<Batch*> queue_;
    std::vector<Batch*> free_;
    std::atomic<uint64_t> done_{0};
    bool stop_ = false, exited_ = false;
};

}  // namespace

std::unique_ptr<Backend> CreateThreadedBackend(std::unique_ptr<Backend> inner) {
    return std::make_unique<Threaded>(std::move(inner), false, app::Renderer::D3D12);
}

std::unique_ptr<Backend> CreateThreadedBackend(std::unique_ptr<Backend> inner, app::Renderer renderer) {
    return std::make_unique<Threaded>(std::move(inner), true, renderer);
}

}  // namespace gpu
