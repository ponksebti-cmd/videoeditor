#include "ve_audio.hpp"
#include "ve_media.hpp"
#include <algorithm>
#include <cmath>
#include <dlfcn.h>
#include <cstdio>

namespace ve {

AudioMixer::AudioMixer() : backend_(detect_backend()) {}

std::string AudioMixer::detect_backend() {
    // Audio backends are probed dynamically; the mix engine itself is portable
    // float32 DSP and always available (offline render + WAV stream + optional device).
    void *p = dlopen("libpulse-simple.so.0", RTLD_LAZY);
    if (p) { dlclose(p); return "PulseAudio + float32 DSP"; }
    p = dlopen("libasound.so.2", RTLD_LAZY);
    if (p) { dlclose(p); return "ALSA + float32 DSP"; }
    return "Portable float32 DSP (WAV stream)";
}

void AudioMixer::mix(const std::vector<AudioSegment> &segs, double start, double duration,
                     int sample_rate, std::vector<float> &left, std::vector<float> &right,
                     const MediaResolver &resolver, double master_gain) {
    int frames = std::max(0, (int)std::llround(duration * sample_rate));
    left.assign(frames, 0.0f);
    right.assign(frames, 0.0f);
    if (frames == 0) return;

    for (const auto &s : segs) {
        if (s.media_id.empty() || s.gain <= 0) continue;
        double seg_end = s.timeline_start + s.duration;
        if (seg_end <= start || s.timeline_start >= start + duration) continue;
        auto media = resolver(s.media_id);
        if (!media || !media->info().has_audio) continue;

        double clip_a = std::max(start, s.timeline_start);
        double clip_b = std::min(start + duration, seg_end);
        double local_start = s.media_offset + (clip_a - s.timeline_start) * s.speed;
        double local_dur = (clip_b - clip_a) * s.speed;
        std::vector<float> cl, cr;
        if (!media->audio_range(local_start, local_dur, sample_rate, cl, cr)) continue;

        int offset = (int)std::llround((clip_a - start) * sample_rate);
        double pan = std::clamp(s.pan, -1.0, 1.0);
        double gl = std::cos((pan + 1.0) * M_PI / 4.0) * M_PI_2 / 2.0; // constant-power-ish
        double gr = std::sin((pan + 1.0) * M_PI / 4.0) * M_PI_2 / 2.0;
        double fin = std::max(0.0, s.fade_in), fout = std::max(0.0, s.fade_out);
        for (size_t i = 0; i < cl.size(); ++i) {
            int idx = offset + (int)i;
            if (idx < 0 || idx >= frames) continue;
            double t = (clip_a - s.timeline_start) + (double)i / sample_rate;
            double env = s.gain;
            if (fin > 1e-4) env *= std::clamp(t / fin, 0.0, 1.0);
            if (fout > 1e-4) env *= std::clamp((s.duration - t) / fout, 0.0, 1.0);
            left[idx]  += (float)(cl[i] * env * gl);
            right[idx] += (float)(cr[i] * env * gr);
        }
    }
    // Master gain + tanh soft limiter
    for (int i = 0; i < frames; ++i) {
        left[i]  = (float)(std::tanh(left[i] * master_gain * 1.15) * 0.92);
        right[i] = (float)(std::tanh(right[i] * master_gain * 1.15) * 0.92);
    }
}

std::vector<float> AudioMixer::waveform(const std::string &media_id, int buckets,
                                        const MediaResolver &resolver) {
    std::vector<float> out(std::max(1, buckets), 0.0f);
    auto m = resolver(media_id);
    if (!m || !m->info().has_audio) return out;
    return m->waveform(std::max(1, buckets));
}

} // namespace ve
