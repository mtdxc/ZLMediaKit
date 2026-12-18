#include "AudioMixer.h"
#include <map>
#include <set>
#include <vector>

namespace mediakit {

static std::map<std::string, std::weak_ptr<AudioMixer>> instances;
AudioMixer::Ptr AudioMixer::getInstance(const std::string& app) {
    auto it = instances.find(app);
    if (it != instances.end()) {
        return it->second.lock();
    }
    return nullptr;
}

AudioMixer::Ptr AudioMixer::getOrCreate(const std::string& app, int max_mixer) {
    Ptr mixer = getInstance(app);
    if (!mixer) {
        mixer = std::make_shared<AudioMixer>(max_mixer);
        instances[app] = mixer;
    }
    return mixer;
}

// 按需混音
void AudioMixer::mix() {
    struct MixerItem {
        RtpPacket::Ptr frame;
        std::vector<int16_t> samples;
        std::string name;
    };

    // 根据level排序的列表
    std::list<MixerItem> mixed_frames;
    for (auto &kv : _frames) {
        std::list<RtpPacket::Ptr> &frames = kv.second;
        // Process frames for each participant
        if (frames.empty()) {
            continue; // Skip if no frames for this participant
        }
        auto frame = frames.front();
        frames.pop_front();
        MixerItem mi = {frame, {}, kv.first};
        bool inserted = false;
        for (auto it = mixed_frames.begin(); it != mixed_frames.end(); ++it) {
            if (it->frame->audio_level < frame->audio_level) {
                mixed_frames.insert(it, mi);
                inserted = true;
                break;
            }
        }
        if (!inserted && mixed_frames.size() < _max_mixer) {
            mixed_frames.push_back(mi);
        }
        if (mixed_frames.size() > _max_mixer) {
            mixed_frames.pop_back();
        }
    }

    RtpPacket::Ptr mixedRtp;
    std::set<std::string> mixed_names;
    if (mixed_frames.size() == 1) { // 一人不转码
        auto& mi = mixed_frames.front();
        mixedRtp = mi.frame;
        mixed_names.insert(mi.name);
    }
    else if(mixed_frames.size() == 2 && _out_funcs.size() == 2) {
        // 两人交换回调不混音
        for (auto &kv : _out_funcs) {
            for (auto &mi : mixed_frames) {
                if (mi.name == kv.first) {
                    continue;
                }
                kv.second(mi.frame);
            }
        }
        return; // 两人且_out_funcs.size() == 2的情况处理完后直接返回，不再进行混音
    } else {
        // 混音
        std::vector<int16_t> mixed_samples;
        for (auto &kv : mixed_frames) {
            MixerItem &mi = kv;
            mixed_names.insert(mi.name);
            _dec_func(mi.frame, mi.samples);
            for (int i=0; i< mi.samples.size(); ++i) {
                if (i >= mixed_samples.size()) {
                    mixed_samples.push_back(mi.samples[i]);
                } else {
                    mixed_samples[i] += mi.samples[i];
                }
            }
        }
        // 编码
        if (_out_funcs.size() != mixed_names.size()) {
            mixedRtp = RtpPacket::create();
            _enc_func(mixedRtp, mixed_samples);
        }
        // 回调参与混音的每个参与者，发送去掉自己声音的混音数据
        for (auto &kv : mixed_frames) {
            MixerItem &mi = kv;
            auto it = _out_funcs.find(mi.name);
            if (it != _out_funcs.end()) {
                std::vector<int16_t> out_samples = mixed_samples;
                for (int i = 0; i < mixed_samples.size(); ++i) {
                    // You could do something with each mixed sample if needed
                    out_samples[i] -= mi.samples[i];
                }
                auto rtp = RtpPacket::create();
                _enc_func(rtp, out_samples);
                it->second(rtp);
            }
        }
    }
    // 回调其他监听者
    if (_out_funcs.size() != mixed_names.size()) {
        for (auto &kv : _out_funcs) {
            if (mixed_names.find(kv.first) == mixed_names.end()) {
                kv.second(mixedRtp);
            }
        }
    }
}
} // namespace mediakit