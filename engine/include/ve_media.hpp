/* FFmpeg media source: probing, seeking, video decoding, audio resampling,
 * JPEG thumbnails and procedural sample generation. */
#ifndef VE_MEDIA_HPP
#define VE_MEDIA_HPP

#include "ve_api.h"
#include "ve_memory.hpp"
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <mutex>

struct AVFormatContext;
struct AVCodecContext;
struct SwsContext;
struct SwrContext;
struct AVPacket;
struct AVFrame;

namespace ve {

struct MediaInfo {
    std::string id, name, path, kind, codec;
    double duration = 0;
    int width = 0, height = 0;
    double fps = 0;
    int sample_rate = 0, channels = 0;
    bool has_video = false, has_audio = false;

    ve_media_info to_c() const;
};

class MediaSource {
public:
    static std::shared_ptr<MediaSource> open(const std::string &path, const std::string &id);
    ~MediaSource();

    MediaSource(const MediaSource &) = delete;
    MediaSource &operator=(const MediaSource &) = delete;

    const MediaInfo &info() const { return info_; }
    size_t cache_size() const { return cache_.size(); }
    Frame video_at(double time_sec, int out_w, int out_h);
    bool audio_range(double start, double duration, int sample_rate,
                     std::vector<float> &left, std::vector<float> &right);
    std::vector<uint8_t> thumbnail(int w, int h);
    std::vector<float> waveform(int buckets);

private:
    MediaSource() = default;
    bool open_file(const std::string &path, const std::string &id);
    Frame decode_video(double time_sec, int out_w, int out_h);
    bool ensure_video_ctx();
    bool ensure_audio_ctx();
    void reset_video_decoder();
    void reset_audio_decoder();

    MediaInfo info_;
    AVFormatContext *fmt_ = nullptr;
    AVCodecContext *vctx_ = nullptr, *actx_ = nullptr;
    SwsContext *sws_ = nullptr;
    SwrContext *swr_ = nullptr;
    int vstream_ = -1, astream_ = -1;
    double last_video_pts_ = -1e9;
    double last_audio_pts_ = -1e9;
    int64_t last_seek_us_ = INT64_MIN;
    int sws_w_ = 0, sws_h_ = 0;
    int sws_out_w_ = 0, sws_out_h_ = 0;
    int swr_rate_ = 0;
    std::mutex mu_;
    std::map<int64_t, Frame> cache_; // key = time in milliseconds
};

std::string ffmpeg_version_string();
std::string luajit_version_string();
std::vector<uint8_t> encode_jpeg(const uint8_t *rgba, int w, int h, int quality);
bool probe_file(const std::string &path, MediaInfo &out);
MediaInfo generate_sample(const std::string &root, const std::string &kind,
                          const std::string &name, double duration);

} // namespace ve
#endif
