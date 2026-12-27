#pragma once
#include <atomic>
#include <cstdint>
#include <functional>

namespace audio {

constexpr uint32_t kRate = 48000;
// the console's speaker bins: front left, front right, centre, sub, back left, back right
constexpr uint32_t kConsoleChannels = 6;
// and a pair the console has not, side left and side right, silent but for HasSides
constexpr uint32_t kChannels = 8;

// starts the platform output, which pulls interleaved float frames of kChannels from render.
// Returns once the device is open and IsSurround is known.
void StartOutput(std::function<void(float* out, uint32_t frames)> render);

// the mix is 5.1: by the audio output setting, or on automatic when the default device has 5.1 speakers
bool IsSurround();
// the mix has the side pair too: for 7.1 speakers and for Windows' spatial sound
bool HasSides();
// the audio output setting is mono: the stereo mix plays as one channel on the front pair
bool IsMono();

// audio output setting, any thread; a change applies at once
constexpr uint32_t kOutputAuto = 0;
constexpr uint32_t kOutputStereo = 1;
constexpr uint32_t kOutputSurround = 2;
constexpr uint32_t kOutputMono = 3;
constexpr uint32_t kOutputSurround71 = 4;  // 5.1 where the device has no side pair beside its back one
constexpr uint32_t kOutputSpatial = 5;     // Windows' spatial sound (Sonic, Atmos, DTS), automatic when that is off
constexpr uint32_t kOutputLast = kOutputSpatial;
void SetOutputMode(uint32_t mode);
void SetPaused(bool paused);  // any thread: the output stops and holds its queue

// the output device's thread: plays through Windows' spatial sound until the device goes or run is false. False when
// spatial sound is off or missing
bool PlaySpatial(const std::function<void(float* out, uint32_t frames)>& render, const std::function<bool()>& run,
                 const std::function<bool()>& paused, const std::function<void()>& opened);

// for the sound capture: what was left to play when the last block was asked for, and how often nothing was
inline std::atomic<uint32_t> g_queue_ms{0};
inline std::atomic<uint32_t> g_starved{0};

}  // namespace audio
