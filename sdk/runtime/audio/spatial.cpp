// mixer output through Windows' spatial sound: the mix on its fixed 7.1 speakers, which the format the player picked in
// Windows (Sonic, Dolby Atmos, DTS) makes into sound around the head or the room
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <spatialaudioclient.h>
#include <wrl/client.h>

#include <algorithm>
#include <string>
#include <vector>

#include "audio/audio.h"
#include "audio/sub_filter.h"
#include "core/log.h"

namespace audio {

namespace {

using Microsoft::WRL::ComPtr;

// in the mix's order
constexpr AudioObjectType kSpeakers[kChannels] = {
    AudioObjectType_FrontLeft, AudioObjectType_FrontRight, AudioObjectType_FrontCenter, AudioObjectType_LowFrequency,
    AudioObjectType_BackLeft,  AudioObjectType_BackRight,  AudioObjectType_SideLeft,    AudioObjectType_SideRight};
constexpr uint32_t kSub = 3;  // its place there
constexpr uint32_t kFrames = 96;  // a block, as xaudio2.cpp renders

struct Event {
    HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Event() = default;
    Event(const Event&) = delete;
    ~Event() { CloseHandle(handle); }
};

ComPtr<IMMDeviceEnumerator> Devices() {
    ComPtr<IMMDeviceEnumerator> all;
    CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&all));
    return all;
}

std::wstring DefaultId(IMMDeviceEnumerator& all) {
    ComPtr<IMMDevice> device;
    LPWSTR id = nullptr;
    if (FAILED(all.GetDefaultAudioEndpoint(eRender, eConsole, &device)) || FAILED(device->GetId(&id))) return {};
    std::wstring name = id;
    CoTaskMemFree(id);
    return name;
}

ComPtr<ISpatialAudioObjectRenderStream> Open(IMMDeviceEnumerator& all, HANDLE event) {
    ComPtr<IMMDevice> device;
    ComPtr<ISpatialAudioClient> client;
    if (FAILED(all.GetDefaultAudioEndpoint(eRender, eConsole, &device)) ||
        FAILED(device->Activate(__uuidof(ISpatialAudioClient), CLSCTX_INPROC_SERVER, nullptr, &client))) {
        return nullptr;
    }
    UINT32 dynamic = 0;  // none while spatial sound is off
    if (FAILED(client->GetMaxDynamicObjectCount(&dynamic)) || !dynamic) return nullptr;
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wf.nChannels = 1;
    wf.nSamplesPerSec = kRate;
    wf.wBitsPerSample = 32;
    wf.nBlockAlign = sizeof(float);
    wf.nAvgBytesPerSec = kRate * sizeof(float);
    SpatialAudioObjectRenderStreamActivationParams params{};
    params.ObjectFormat = &wf;
    uint32_t mask = 0;
    for (AudioObjectType t : kSpeakers) mask |= uint32_t(t);
    params.StaticObjectTypeMask = AudioObjectType(mask);
    params.Category = AudioCategory_GameEffects;
    params.EventHandle = event;
    PROPVARIANT blob;
    PropVariantInit(&blob);
    blob.vt = VT_BLOB;
    blob.blob.cbSize = sizeof(params);
    blob.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
    ComPtr<ISpatialAudioObjectRenderStream> stream;
    HRESULT r = client->ActivateSpatialAudioStream(&blob, __uuidof(ISpatialAudioObjectRenderStream), &stream);
    if (FAILED(r)) {
        LOGR("audio: spatial sound refused, %08lX", static_cast<unsigned long>(r));
        return nullptr;
    }
    return stream;
}

}  // namespace

bool PlaySpatial(const std::function<void(float*, uint32_t)>& render, const std::function<bool()>& run,
                 const std::function<bool()>& paused, const std::function<void()>& opened) {
    Event event;
    ComPtr<IMMDeviceEnumerator> all = Devices();
    if (!all) return false;
    std::wstring id = DefaultId(*all.Get());
    ComPtr<ISpatialAudioObjectRenderStream> stream = Open(*all.Get(), event.handle);
    if (!stream) return false;
    ComPtr<ISpatialAudioObject> objects[kChannels];
    for (uint32_t c = 0; c < kChannels; c++) {
        if (FAILED(stream->ActivateSpatialAudioObject(kSpeakers[c], &objects[c]))) return false;
    }
    if (FAILED(stream->Start())) return false;
    opened();
    std::vector<float> mix(size_t(kFrames) * kChannels);
    SubFilter sub_filter;
    uint32_t left = 0;  // frames of the block yet to go out
    bool stopped = false;
    ULONGLONG looked = GetTickCount64();
    while (run()) {
        if (paused() != stopped) {
            stopped = !stopped;
            if (FAILED(stopped ? stream->Stop() : stream->Start())) return true;
        }
        if (GetTickCount64() - looked > 1000) {  // XAudio2 follows the player's default device, so does this
            looked = GetTickCount64();
            if (DefaultId(*all.Get()) != id) break;
        }
        if (stopped) {
            Sleep(10);
            continue;
        }
        if (WaitForSingleObject(event.handle, 100) != WAIT_OBJECT_0) continue;
        UINT32 dynamic = 0, frames = 0;
        if (FAILED(stream->BeginUpdatingAudioObjects(&dynamic, &frames))) return true;
        float* out[kChannels] = {};
        bool good = true;
        for (uint32_t c = 0; c < kChannels; c++) {
            BYTE* bytes = nullptr;
            UINT32 size = 0;
            good = good && SUCCEEDED(objects[c]->GetBuffer(&bytes, &size)) && size >= frames * sizeof(float);
            out[c] = reinterpret_cast<float*>(bytes);
        }
        for (uint32_t i = 0; good && i < frames; i++) {
            if (!left) {
                render(mix.data(), kFrames);
                for (uint32_t k = 0; k < kFrames; k++) {
                    float& sub = mix[k * kChannels + kSub];
                    sub = sub_filter.Run(sub);
                }
                left = kFrames;
            }
            const float* f = &mix[size_t(kFrames - left) * kChannels];
            for (uint32_t c = 0; c < kChannels; c++) out[c][i] = f[c];
            left--;
        }
        if (FAILED(stream->EndUpdatingAudioObjects()) || !good) return true;
    }
    stream->Stop();
    return true;
}

}  // namespace audio
