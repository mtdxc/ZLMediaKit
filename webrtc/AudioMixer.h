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
    std::map<std::string, std::pair<OutFunc, CodecId>> _out_funcs;
    int _max_mixer = 6;
    int _frame_ms = 20; // Default frame duration in milliseconds
    RtpInfo::Ptr _rtp_gen[CodecMax];
    AudioTrack::Ptr _cfg[CodecMax];
#if defined(ENABLE_FFMPEG)
    FFmpegDecoder::Ptr _dec[CodecMax];
    FFmpegEncoder::Ptr _enc[CodecMax];
    FFmpegSwr::Ptr _swr[CodecMax];
#endif
    RtpPacket::Ptr cloneRtp(const RtpPacket::Ptr &rtp);
public:
    AudioMixer(int max_mixer = 6);
    using Ptr = std::shared_ptr<AudioMixer>;
    static Ptr getInstance(const std::string& app);
    static Ptr getOrCreate(const std::string& app, int max_mixer = 6);

    bool setMaxMixer(int val) { _max_mixer = val; return true; }
    int getMaxMixer() const { return _max_mixer; }
    void setFrameMs(int frame_ms) { _frame_ms = frame_ms; }
    int getFrameMs() const { return _frame_ms; }
    RtpPacket::Ptr EncFunc(const std::vector<int16_t>& samples, CodecId codec);
    int DecFunc(RtpPacket::Ptr data, std::vector<int16_t>& samples, int sample_rate);
    // 注册帧输出回调
    void setFrameCb(const std::string& name, OutFunc out_func, CodecId c) {
        if (name.empty()) {
            return;
        }
        if (out_func) {
            _out_funcs[name] = std::make_pair(out_func, c);
        } else {
            _out_funcs.erase(name);
        }
    }
    // 输入音频帧
    void inputFrame(const std::string& name, const RtpPacket::Ptr &rtp);
    void mix();
};
} // namespace mediakit
#endif // _ZLM_AUDIO_MIXER_H