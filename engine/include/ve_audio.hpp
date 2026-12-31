/* Audio processing: sample-accurate timeline mixing, gain/fade/pan automation,
 * soft-clip master limiter, waveform analysis and pluggable audio backend. */
#ifndef VE_AUDIO_HPP
#define VE_AUDIO_HPP

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ve {

class MediaSource;

struct AudioSegment {
    std::string media_id;
    double timeline_start = 0;
    double media_offset = 0;
    double duration = 0;
    double gain = 1.0;
    double fade_in = 0;
    double fade_out = 0;
    double pan = 0; // -1 left .. +1 right
    double speed = 1.0;
};

using MediaResolver = std::function<std::shared_ptr<MediaSource>(const std::string &)>;

class AudioMixer {
public:
    AudioMixer();
    std::string backend_name() const { return backend_; }

    void mix(const std::vector<AudioSegment> &segs, double start, double duration,
             int sample_rate, std::vector<float> &left, std::vector<float> &right,
             const MediaResolver &resolver, double master_gain = 1.0);
    std::vector<float> waveform(const std::string &media_id, int buckets,
                                const MediaResolver &resolver);

private:
    std::string detect_backend();
    std::string backend_;
};

} // namespace ve
#endif
