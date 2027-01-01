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

// the music alone, both sides as one, is carried through night mode and the volume on a bin that is done with by then
constexpr uint32_t kSong = dsound::kMixBins - 1;

void Scale(float* frame, float gain) {
    for (uint32_t c = 0; c < audio::kChannels; c++) frame[c] *= gain;
    frame[kSong] *= gain;
}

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
            Scale(bins, g);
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

// Sub boost: for stereo speakers that split off a sub of their own. The console's stereo leaves the sub's channel out,
// which only the game's six channel scenes have: its bass goes to both fronts. No sound the game plays itself is sent there, so
// the bass of the mix itself is lifted too, by 3 to 4 dB: at 1 of all but the music, at 2 of all, at 3 of the music.
// The filter is a gentle one: the steep one of a real sub channel is 7 ms late, and the same sound in the fronts would
// lose its bass around 70 Hz to it. The mix is held under full scale by the block.
class SubBass {
public:
    void Run(float* bins, uint32_t frames, uint32_t strength) {
        if (!strength && share_ == 0 && rest_ == 0 && song_ == 0 && gain_ == 1) {
            low_[0] = low_[1] = 0;
            return;
        }
        // a receiver plays a sub channel 10 dB up; half of that from each front adds up to the same in one sub
        constexpr float kShare = 1.58f, kLift = 0.8f;
        bool rest = strength == 1 || strength == 2, song = strength >= 2;
        float want = rest ? kShare : 0, want_rest = rest ? kLift : 0, want_song = song ? kLift : 0;
        constexpr float kMove = kShare / (0.050f * audio::kRate);  // a sample's step, a change takes 50 ms at most
        static const float kPass = 1 - std::exp(-2 * 3.14159265f * 120 / audio::kRate);
        float peak = 0;
        for (uint32_t i = 0; i < frames; i++) {
            float* f = bins + size_t(i) * dsound::kMixBins;
            share_ += std::clamp(want - share_, -kMove, kMove);
            rest_ += std::clamp(want_rest - rest_, -kMove, kMove);
            song_ += std::clamp(want_song - song_, -kMove, kMove);
            // as two speakers fold it
            float left = f[2] * 0.707f + f[4] * 0.707f, right = f[2] * 0.707f + f[5] * 0.707f;
            float all = (f[0] + left + f[1] + right) / 2;
            float in = f[3] * share_ + (all - f[kSong]) * rest_ + f[kSong] * song_;
            low_[0] += (in + 1e-20f - low_[0]) * kPass;
            low_[1] += (low_[0] - low_[1]) * kPass;
            f[0] += low_[1];
            f[1] += low_[1];
            peak = std::max({peak, std::fabs(f[0] + left), std::fabs(f[1] + right)});
        }
        constexpr float kFull = 0.98f;
        float to = gain_ + (1 - gain_) * (1 - std::exp(-float(frames) / (0.150f * audio::kRate)));
        if (to > 0.999f) to = 1;
        if ((share_ > 0 || song_ > 0) && peak * to > kFull) to = kFull / peak;
        uint32_t glide = to < gain_ ? std::min(frames, 16u) : frames;
        if (gain_ != 1 || to != 1) {
            for (uint32_t i = 0; i < frames; i++, bins += dsound::kMixBins) {
                float g = i < glide ? gain_ + (to - gain_) * float(i + 1) / float(glide) : to;
                Scale(bins, g);
            }
        }
        gain_ = to;
    }

private:
    float low_[2] = {}, share_ = 0, rest_ = 0, song_ = 0, gain_ = 1;
};

void Volume(float* bins, uint32_t frames) {
    static float now = 1;  // the output thread's; a change is spread over the block
    float to = sound::SliderGain(g_options.master_volume);
    if (now == 1 && to == 1) return;
    float step = (to - now) / float(frames);
    for (uint32_t i = 0; i < frames; i++, bins += dsound::kMixBins) {
        now += step;
        Scale(bins, now);
    }
    now = to;
}

void Mix(float* bins, uint32_t frames) {
    static constexpr float kSizes[] = {0.84f, 0.92f, 1, 1.09f, 1.18f};
    static Evener night;
    static SubBass sub;
    dsound::SetHeadSize(kSizes[std::min(g_options.head_size, 4u)]);
    const float* song = dsound::Tapped();  // the game's music is a stereo stream, on the fronts alone
    for (uint32_t i = 0; i < frames; i++) bins[size_t(i) * dsound::kMixBins + kSong] = (song[i * 2] + song[i * 2 + 1]) / 2;
    night.Run(bins, frames, g_options.night_mode);
    Volume(bins, frames);
    sub.Run(bins, frames, audio::IsSurround() ? 0 : g_options.sub_bass);
}

}  // namespace

float sound::SliderGain(uint32_t percent) {
    float part = float(std::min(percent, 100u)) / 100;
    return part * part;
}

void sound::Start() {
    dsound::SetLevelHook(Level);
    dsound::TapCreator(kMusic);
    dsound::SetMixHook(Mix);
}
