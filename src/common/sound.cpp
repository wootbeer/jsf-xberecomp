#include "common/sound.h"

#include <algorithm>
#include <cmath>

#include "audio/audio.h"
#include "common/options.h"
#include "xdk/dsound.h"

namespace {

// where the game's code goes on after it made a stream: one for each kind it plays (0x00187280), and Bink's buffer
constexpr uint32_t kDialog = 0x00187451, kMusic = 0x00187546, kScene = 0x00187621, kSceneStereo = 0x0018768D;
constexpr uint32_t kBink = 0x0027087C;

float Level(uint32_t creator) {
    switch (creator) {
        case kMusic: return sound::SliderGain(g_options.music_volume);
        case kDialog: return sound::SliderGain(g_options.voice_volume);
        case kScene:
        case kSceneStereo:
        case kBink: return sound::SliderGain(g_options.movie_volume);
        default: return sound::SliderGain(g_options.effects_volume);
    }
}

// Night mode: how loud the mix is over a moment is brought towards one level, quiet up and loud down. By the block, two thirds of a ms,
// so nothing is held back; a block's own peak is seen before it is played, and is not let over full scale.
class Evener {
public:
    void Run(float* bins, uint32_t frames, uint32_t strength) {
        if (!strength && gain_ == 1) {
            power_ = 0;
            return;
        }
        float power = 0, peak = 0;
        for (uint32_t i = 0; i < frames; i++) {
            const float* f = bins + size_t(i) * dsound::kMixBins;
            // as two speakers would fold it
            float centre = f[2] * 0.707f;
            float left = f[0] + centre + (f[4] + f[6]) * 0.707f, right = f[1] + centre + (f[5] + f[7]) * 0.707f;
            power += (left * left + right * right) / 2;
            peak = std::max({peak, std::fabs(left), std::fabs(right)});
            for (uint32_t c = 0; c < audio::kChannels; c++) peak = std::max(peak, std::fabs(f[c]));
        }
        power /= float(frames);
        float seconds = float(frames) / audio::kRate;
        power_ += (power - power_) * (1 - std::exp(-seconds / (power > power_ ? 0.010f : 0.400f)));
        float want = strength ? Gain(10 * std::log10(power_ + 1e-12f), strength) : 1;
        float to = gain_ + (want - gain_) * (1 - std::exp(-seconds / (want < gain_ ? 0.005f : 0.150f)));
        if (!strength && std::fabs(to - 1) < 0.001f) to = 1;
        constexpr float kFull = 0.98f;
        if (strength && peak * to > kFull) to = kFull / peak;
        // down within the block's first third of a millisecond, up over all of it
        uint32_t glide = to < gain_ ? std::min(frames, 16u) : frames;
        for (uint32_t i = 0; i < frames; i++, bins += dsound::kMixBins) {
            float g = i < glide ? gain_ + (to - gain_) * float(i + 1) / float(glide) : to;
            for (uint32_t c = 0; c < audio::kChannels; c++) bins[c] *= g;
        }
        gain_ = to;
    }

private:
    static float Gain(float level, uint32_t strength) {
        constexpr float kMiddle = -17;  // dB, left as it is
        float share = strength >= 2 ? 0.7f : 0.45f, most = strength >= 2 ? 12.0f : 6.0f;
        float up = std::min((kMiddle - level) * share, most);
        // what is all but silent stays so
        if (up > 0) up *= std::clamp((level + 65) / 15, 0.0f, 1.0f);
        return std::pow(10.0f, up / 20);
    }

    float power_ = 0, gain_ = 1;
};

void Volume(float* bins, uint32_t frames) {
    static float now = 1;  // the output thread's; a change is spread over the block
    float to = sound::SliderGain(g_options.master_volume);
    if (now == 1 && to == 1) return;
    float step = (to - now) / float(frames);
    for (uint32_t i = 0; i < frames; i++, bins += dsound::kMixBins) {
        now += step;
        for (uint32_t c = 0; c < audio::kChannels; c++) bins[c] *= now;
    }
    now = to;
}

void Mix(float* bins, uint32_t frames) {
    static Evener night;
    night.Run(bins, frames, g_options.night_mode);
    Volume(bins, frames);
}

}  // namespace

float sound::SliderGain(uint32_t percent) {
    float part = float(std::min(percent, 100u)) / 100;
    return part * part;
}

void sound::Start() {
    dsound::SetLevelHook(Level);
    dsound::SetMixHook(Mix);
}
