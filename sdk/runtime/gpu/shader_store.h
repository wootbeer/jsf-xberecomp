// The shaders this player's game has drawn with, compiled, and the pipelines made of them, in one file beside the exe:
// the next run has them before the game first asks.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3dcommon.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <span>
#include <unordered_set>
#include <vector>

#include "gpu/backend_common.h"

namespace gpu {

// Any thread, past Open. Records are only ever added, each with its own check: a run killed while writing one costs
// that one.
class ShaderStore {
public:
    ShaderStore() = default;
    ShaderStore(const ShaderStore&) = delete;
    ShaderStore& operator=(const ShaderStore&) = delete;
    ~ShaderStore();
    // api names the file; code gets each shader kept
    void Open(const wchar_t* api, const std::function<void(uint64_t, Microsoft::WRL::ComPtr<ID3DBlob>)>& code);
    void AddCode(uint64_t hash, ID3DBlob* code);
    void AddPipeline(const PsoKey& k);
    // the pipelines kept whose shaders are too, for targets of one sample or this many
    std::vector<PsoKey> Pipelines(uint32_t samples) const;

private:
    bool Read(std::span<const uint8_t> data, const std::function<void(uint64_t, Microsoft::WRL::ComPtr<ID3DBlob>)>& code,
              size_t& good);
    void Write(uint32_t kind, uint64_t id, const void* p, size_t n);
    mutable std::mutex lock_;
    FILE* file_ = nullptr;
    uint64_t size_ = 0;
    std::unordered_set<uint64_t> code_;
    std::unordered_set<uint64_t> keys_;
    std::vector<PsoKey> pipelines_;
};

}  // namespace gpu
