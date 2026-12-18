#ifndef _ZLM_AUDIO_MIXER_H
#define _ZLM_AUDIO_MIXER_H

#include <map>
#include <list>
#include <memory>
#include <functional>
#include "Rtsp/Rtsp.h"
#include "Util/TimeTicker.h"
namespace mediakit {
class AudioMixer {
    using OutFunc = std::function<void(const RtpPacket::Ptr &)>;
    using DecFunc = std::function<int (RtpPacket::Ptr data, std::vector<int16_t>& samples)>;
    using EncFunc = std::function<int (RtpPacket::Ptr data, std::vector<int16_t>& samples)>;
    toolkit::Ticker _ticker;
    std::map<std::string, std::list<RtpPacket::Ptr>> _frames;
    std::map<std::string, OutFunc> _out_funcs;
    DecFunc _dec_func;
    EncFunc _enc_func;
    int _max_mixer = 6;
    int _frame_ms = 20; // Default frame duration in milliseconds
public:
    AudioMixer(int max_mixer = 6, int frame_ms = 20) : _max_mixer(max_mixer), _frame_ms(frame_ms) {}
    using Ptr = std::shared_ptr<AudioMixer>;
    static Ptr getInstance(const std::string& app);
    static Ptr getOrCreate(const std::string& app, int max_mixer = 6);

    bool setMaxMixer(int val) { _max_mixer = val; return true; }
    int getMaxMixer() const { return _max_mixer; }
    void setFrameMs(int frame_ms) { _frame_ms = frame_ms; }
    int getFrameMs() const { return _frame_ms; }
    void setDecFunc(DecFunc dec_func) {
        _dec_func = dec_func;
    }
    void setEncFunc(EncFunc enc_func) {
        _enc_func = enc_func;
    }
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