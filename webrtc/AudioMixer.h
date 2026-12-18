#ifndef _ZLM_AUDIO_MIXER_H
#define _ZLM_AUDIO_MIXER_H

#include <map>
#include <list>
#include <memory>
#include <functional>
#include "Rtsp/Rtsp.h"
#include "Util/TimeTicker.h"
#include "Extension/Track.h"
#include "Codec/Transcode.h"
#include "Rtsp/RtpCodec.h"

namespace mediakit {
class AudioMixer {
    using OutFunc = std::function<void(const RtpPacket::Ptr &)>;
    toolkit::Ticker _ticker;
    std::map<std::string, std::list<RtpPacket::Ptr>> _frames;
    std::map<std::string, OutFunc> _out_funcs;
    int _max_mixer = 6;
    int _frame_ms = 20; // Default frame duration in milliseconds
    CodecId _codec;
    RtpInfo::Ptr _rtp_gen;
    AudioTrack::Ptr _cfg;
#if defined(ENABLE_FFMPEG)
    FFmpegDecoder::Ptr _dec;
    FFmpegEncoder::Ptr _enc;
#endif
    RtpPacket::Ptr cloneRtp(const RtpPacket::Ptr &rtp);
public:
    AudioMixer(CodecId c, int max_mixer = 6);
    using Ptr = std::shared_ptr<AudioMixer>;
    static Ptr getInstance(const std::string& app);
    static Ptr getOrCreate(const std::string& app, CodecId c, int max_mixer = 6);

    bool setMaxMixer(int val) { _max_mixer = val; return true; }
    int getMaxMixer() const { return _max_mixer; }
    void setFrameMs(int frame_ms) { _frame_ms = frame_ms; }
    int getFrameMs() const { return _frame_ms; }
    RtpPacket::Ptr EncFunc(const std::vector<int16_t>& samples);
    int DecFunc(RtpPacket::Ptr data, std::vector<int16_t>& samples);
    // 注册帧输出回调
    void setFrameCb(const std::string& name, OutFunc out_func) {
        if (name.empty()) {
            return;
        }
        if (out_func) {
            _out_funcs[name] = out_func;
        } else {
            _out_funcs.erase(name);
        }
    }
    // 输入音频帧
    void inputFrame(const std::string& name, const RtpPacket::Ptr &rtp) {
        // Implementation for adding audio frame to the mixer
        auto &frames = _frames[name];
        frames.push_back(rtp);
        while(frames.size() > 10) {
            frames.pop_front();
        }
        if (_ticker.elapsedTime() >= _frame_ms) {
            _ticker.resetTime();
            // Process audio frames every 20ms
            mix();
        }
    }
    void mix();
};
} // namespace mediakit
#endif // _ZLM_AUDIO_MIXER_H