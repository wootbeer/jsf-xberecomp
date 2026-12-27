#include "gpu/shader_store.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

#include "app/app.h"
#include "core/log.h"
#include "gpu/shaders.h"

using Microsoft::WRL::ComPtr;

namespace gpu {

namespace {

constexpr uint32_t kMagic = 0x53565343;
constexpr uint32_t kVersion = 1;  // another when a compiler's arguments or what a PsoKey's fields mean change
constexpr uint64_t kSizeMax = 128ull << 20;  // past it the file starts over
constexpr uint32_t kCodeMax = 4u << 20;

struct Header {
    uint32_t magic = kMagic;
    uint32_t version = kVersion;
    uint32_t key_size = sizeof(PsoKey);
    uint32_t reserved = 0;
};
enum : uint32_t { kCode = 1, kPipeline = 2 };
struct Record {
    uint32_t kind;
    uint32_t size;
    uint64_t id;  // the source hash
    uint64_t check;
};

uint64_t Check(const Record& r, const void* p) {
    const uint64_t seed[2] = {uint64_t(r.kind) << 32 | r.size, r.id};
    return Hash(p, r.size, Hash(seed, sizeof(seed)));
}

std::vector<uint8_t> ReadWhole(const std::filesystem::path& path) {
    std::vector<uint8_t> data;
    std::error_code ec;
    uint64_t size = std::filesystem::file_size(path, ec);
    if (ec || size > kSizeMax) return data;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        data.resize(size_t(size));
        data.resize(std::fread(data.data(), 1, data.size(), f));
        std::fclose(f);
    }
    return data;
}

}  // namespace

ShaderStore::~ShaderStore() {
    if (file_) std::fclose(file_);
}

// false when the file is another version's; good is where its whole records end
bool ShaderStore::Read(std::span<const uint8_t> data, const std::function<void(uint64_t, ComPtr<ID3DBlob>)>& code,
                       size_t& good) {
    Header h;
    if (data.size() < sizeof(h) || std::memcmp(data.data(), &h, sizeof(h)) != 0) return false;
    size_t at = sizeof(h);
    good = at;
    while (data.size() - at >= sizeof(Record)) {
        Record r;
        std::memcpy(&r, &data[at], sizeof(r));
        at += sizeof(r);
        if (r.size > kCodeMax || r.size > data.size() - at) break;
        const uint8_t* p = data.data() + at;
        if (r.check != Check(r, p)) break;
        at += r.size;
        if (r.kind == kPipeline && r.size == sizeof(PsoKey)) {
            PsoKey k;
            std::memcpy(&k, p, sizeof(k));
            if (keys_.insert(Hash(&k, sizeof(k))).second) pipelines_.push_back(k);
        } else if (r.kind == kCode && r.size && code_.insert(r.id).second) {
            ComPtr<ID3DBlob> blob;
            if (FAILED(D3DCreateBlob(r.size, &blob))) break;
            std::memcpy(blob->GetBufferPointer(), p, r.size);
            code(r.id, std::move(blob));
        }
        good = at;
    }
    return true;
}

void ShaderStore::Open(const wchar_t* api, const std::function<void(uint64_t, ComPtr<ID3DBlob>)>& code) {
    std::lock_guard lock(lock_);
    std::error_code ec;
    std::filesystem::path dir = app::ExeDir() / "shadercache";
    std::filesystem::create_directories(dir, ec);
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::filesystem::path path = dir / (std::filesystem::path(exe).stem().wstring() + L"_" + api + L"_shaders.bin");
    std::vector<uint8_t> data = ReadWhole(path);
    size_t good = 0;
    bool kept = Read(data, code, good);
    // what a killed run left half written goes, the next record follows the last whole one
    if (kept && good < data.size()) std::filesystem::resize_file(path, good, ec);
    if (ec) kept = false;
    file_ = _wfopen(path.c_str(), kept ? L"ab" : L"wb");
    size_ = kept ? good : 0;
    LOGR("shaders kept from earlier runs: %u, pipelines %u, %.1f MB", uint32_t(code_.size()),
         uint32_t(pipelines_.size()), double(size_) / 1048576.0);
    if (!file_) {
        LOGE("new shaders are not kept: %ls can't be written", path.c_str());
        return;
    }
    if (kept) return;
    Header h;
    std::fwrite(&h, sizeof(h), 1, file_);
    std::fflush(file_);
    size_ = sizeof(h);
}

// in one write, so what another copy of the program adds lands before or after it
void ShaderStore::Write(uint32_t kind, uint64_t id, const void* p, size_t n) {
    if (!file_ || size_ + sizeof(Record) + n > kSizeMax) return;
    Record r{kind, uint32_t(n), id, 0};
    r.check = Check(r, p);
    std::vector<uint8_t> out(sizeof(r) + n);
    std::memcpy(out.data(), &r, sizeof(r));
    std::memcpy(out.data() + sizeof(r), p, n);
    if (std::fwrite(out.data(), 1, out.size(), file_) != out.size() || std::fflush(file_) != 0) {
        LOGE("new shaders are no longer kept: the file can't be written");
        std::fclose(file_);
        file_ = nullptr;
        return;
    }
    size_ += out.size();
}

void ShaderStore::AddCode(uint64_t hash, ID3DBlob* code) {
    std::lock_guard lock(lock_);
    if (!code || code->GetBufferSize() > kCodeMax || !code_.insert(hash).second) return;
    Write(kCode, hash, code->GetBufferPointer(), code->GetBufferSize());
}

void ShaderStore::AddPipeline(const PsoKey& k) {
    std::lock_guard lock(lock_);
    if (keys_.insert(Hash(&k, sizeof(k))).second) Write(kPipeline, 0, &k, sizeof(k));
}

std::vector<PsoKey> ShaderStore::Pipelines(uint32_t samples) const {
    std::lock_guard lock(lock_);
    std::vector<PsoKey> out;
    for (const PsoKey& k : pipelines_)
        if (code_.count(k.vs) && code_.count(k.ps) && (k.samples <= 1 || k.samples == samples)) out.push_back(k);
    return out;
}

}  // namespace gpu
