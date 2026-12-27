// Shaders and pipelines built off the render thread.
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

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>

#include "gpu/shader_store.h"

namespace gpu {

// longest a frame missing draws keeps the last whole frame on screen
constexpr auto kHoldMax = std::chrono::milliseconds(200);

// While true every draw waits for its shaders, whatever the setting: the title is making a picture it draws only once,
// which would keep the hole of a draw left out.
inline std::atomic<bool> g_draw_all{false};

// runs job on a build thread; later: once no draw waits for one
void PostBuild(std::function<void()> job, bool later = false);
// logs how long the later jobs posted since start took, once they are through
void LogBuilt(size_t draws, std::chrono::steady_clock::time_point start);
// drops the jobs not started and waits for the running ones, before the renderer they reach goes
void DropBuilds();

// Shaders by source hash, any thread. Register keeps the source, Code compiles it the first time it is asked for.
class ShaderBuilds {
public:
    // null with the errors when it fails
    using Compiler = Microsoft::WRL::ComPtr<ID3DBlob> (*)(const std::string& src, const std::string& entry,
                                                          const std::string& profile, std::string& errors);
    explicit ShaderBuilds(Compiler compiler = CompileDxbc) : compiler_(compiler) {}
    void Open(const wchar_t* api);  // before the first Register: with the shaders earlier runs kept, and keeps the new ones
    ShaderStore& Store() { return store_; }
    uint64_t Register(std::string src, const char* entry, const char* profile);
    ID3DBlob* Code(uint64_t hash);  // null when it does not compile, the errors logged once
    bool Ready(uint64_t hash);      // Code returns at once

private:
    static Microsoft::WRL::ComPtr<ID3DBlob> CompileDxbc(const std::string& src, const std::string& entry,
                                                        const std::string& profile, std::string& errors);
    enum class State { Source, Compiling, Done };
    struct Shader {
        std::string text;
        std::string entry;
        std::string profile;
        Microsoft::WRL::ComPtr<ID3DBlob> code;
        State state = State::Source;
    };
    Compiler compiler_;
    ShaderStore store_;
    std::unordered_map<uint64_t, Shader> shaders_;
    std::mutex lock_;
    std::condition_variable done_;
};

}  // namespace gpu
