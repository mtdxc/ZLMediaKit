#include "AudioMixer.h"
#include <map>
#include <set>
#include <vector>
#include "g711.h"
#include "Extension/Factory.h"
namespace mediakit {
static std::mutex _instance_mutex;
static std::map<std::string, std::weak_ptr<AudioMixer>> instances;
AudioMixer::Ptr AudioMixer::getInstance(const std::string& app) {
    std::lock_guard<std::mutex> lock(_instance_mutex);
    auto it = instances.find(app);
    if (it != instances.end()) {
        return it->second.lock();
    }
    return nullptr;
}

AudioMixer::Ptr AudioMixer::getOrCreate(const std::string& app, CodecId c, int max_mixer) {
    std::lock_guard<std::mutex> lock(_instance_mutex);
    Ptr mixer = getInstance(app);
    if (!mixer) {
#ifndef ENABLE_FFMPEG
        if (c != CodecG711A && c != CodecG711U) {
            return nullptr;
        }
#endif
        mixer = std::make_shared<AudioMixer>(c, max_mixer);
        instances[app] = mixer;
    }
    return mixer;
}

RtpPacket::Ptr AudioMixer::cloneRtp(const RtpPacket::Ptr &rtp) {
    if (!rtp) {
        return nullptr;
    }
    return _rtp_gen->makeRtp(TrackAudio, rtp->getPayload(), rtp->getPayloadSize(), rtp->getHeader()->mark, rtp->ntp_stamp);
}

AudioMixer::AudioMixer(CodecId c, int max_mixer) : _max_mixer(max_mixer), _codec(c) {
    _cfg = std::make_shared<AudioTrackImp>(c, RtpPayload::getClockRateByCodec(c), 1, 16);
    _rtp_gen = std::make_shared<RtpInfo>(10, 1000, _cfg->getAudioSampleRate(), RtpPayload::getPayloadType(*_cfg), 0, TrackAudio);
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
        mixedRtp = cloneRtp(mi.frame);
        mixed_names.insert(mi.name);
    }
    else if(mixed_frames.size() == 2 && _out_funcs.size() == 2) {
        // 两人交换回调不混音
        for (auto &kv : _out_funcs) {
            for (auto &mi : mixed_frames) {
                if (mi.name == kv.first) {
                    continue;
                }
                kv.second(cloneRtp(mi.frame));
            }
        }
        return; // 两人且_out_funcs.size() == 2的情况处理完后直接返回，不再进行混音
    } else {
        // 混音
        std::vector<int16_t> mixed_samples;
        for (auto &kv : mixed_frames) {
            MixerItem &mi = kv;
            mixed_names.insert(mi.name);
            DecFunc(mi.frame, mi.samples);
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
            mixedRtp = EncFunc(mixed_samples);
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
                auto rtp = EncFunc(out_samples);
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

RtpPacket::Ptr AudioMixer::EncFunc(const std::vector<int16_t>& samples) {
    // Implementation for encoding audio samples into RTP packet
    RtpPacket::Ptr ret;
    uint8_t* data = nullptr;
    switch (_codec)
    {
    case CodecG711A:
        ret = _rtp_gen->makeRtp(TrackAudio, nullptr, samples.size(), false, _ticker.createdTime());
        data = ret->getPayload();
        for (int i = 0; i < samples.size(); ++i) {
            data[i] = linear_to_alaw(samples[i]);
        }
        break;
    case CodecG711U:
        /* code */
        ret = _rtp_gen->makeRtp(TrackAudio, nullptr, samples.size(), false, _ticker.createdTime());
        data = ret->getPayload();
        for (int i = 0; i < samples.size(); ++i) {
            data[i] = linear_to_ulaw(samples[i]);
        }
        break;
    default:
#ifdef ENABLE_FFMPEG
        if (!_enc) {
            _enc = std::make_shared<FFmpegEncoder>(_cfg);
        }
        _enc->setOnEncode([&ret, this](const Frame::Ptr &frame) {
            // Handle encoded audio frame if needed
            if (frame) {
                ret = _rtp_gen->makeRtp(TrackAudio, frame->data(), frame->size(), false, frame->pts());
            }
        });
#endif
        break;
    }
    return ret;
}

int AudioMixer::DecFunc(RtpPacket::Ptr rtp, std::vector<int16_t>& samples) {
    // Implementation for decoding RTP packet into audio samples
    uint8_t* data = rtp->getPayload();
    int size = rtp->getPayloadSize();
    switch (_codec) {
        case CodecG711A:
            samples.resize(size);
            for (int i =0; i< size; ++i) {
                samples[i] = alaw_to_linear(data[i]);
            }
            break;
        case CodecG711U:
            samples.resize(size);
            for (int i =0; i< size; ++i) {
                samples[i] = ulaw_to_linear(data[i]);
            }
            break;
        default:
#if defined(ENABLE_FFMPEG)
            if (!_dec) {
                _dec = std::make_shared<FFmpegDecoder>(_cfg);
            }
            _dec->setOnDecode([samples = &samples](const FFmpegFrame::Ptr &frame) {
                // Handle decoded audio frame if needed
                if (frame && frame->nb_samples > 0) {
                    samples->resize(frame->nb_samples);
                    memcpy(samples->data(), frame->data[0], frame->nb_samples * sizeof(int16_t));
                }
            });
            if (_dec) {
                auto frame = Factory::getFrameFromPtr(_codec, (const char*)data, size, rtp->getStampMS(), rtp->getStampMS());
                _dec->inputFrame(frame, false, false);
            }
#endif
            break;
    }
    return 0;
}

} // namespace mediakit