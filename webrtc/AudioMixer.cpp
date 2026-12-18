#include "AudioMixer.h"
#include <algorithm>
#include <cstring>
#include <map>
#include <vector>
#include "g711.h"
#include "Extension/Factory.h"
namespace mediakit {
static std::mutex _instance_mutex;
static std::map<std::string, std::weak_ptr<AudioMixer>> instances;

static int getAudioSampleRate(CodecId codec) {
    switch (codec) {
        case CodecOpus:
            return 48000;
        case CodecL16:
            return 44100;
        default:
            return RtpPayload::getClockRateByCodec(codec);
    }
}

static uint8_t getAudioPayloadType(CodecId codec, const AudioTrack &track) {
    auto payload_type = RtpPayload::getPayloadType(track);
    if (payload_type >= 0) {
        return static_cast<uint8_t>(payload_type);
    }
    switch (codec) {
        case CodecOpus: return 111;
        case CodecL16: return 11;
        default: return 0;
    }
}

static std::vector<int16_t> resample(const std::vector<int16_t> &samples, int source_rate, int target_rate) {
    if (samples.empty() || source_rate <= 0 || target_rate <= 0 || source_rate == target_rate) {
        return samples;
    }
    const auto target_size = static_cast<size_t>((static_cast<uint64_t>(samples.size()) * target_rate + source_rate / 2) / source_rate);
    std::vector<int16_t> result(target_size);
    for (size_t i = 0; i < target_size; ++i) {
        const double source_pos = static_cast<double>(i) * source_rate / target_rate;
        const auto left = (std::min)(static_cast<size_t>(source_pos), samples.size() - 1);
        const auto right = (std::min)(left + 1, samples.size() - 1);
        const double fraction = source_pos - left;
        const auto sample = static_cast<int>(std::lround(samples[left] * (1.0 - fraction) + samples[right] * fraction));
        result[i] = static_cast<int16_t>((std::max)(-32768, (std::min)(32767, sample)));
    }
    return result;
}

AudioMixer::Ptr AudioMixer::getInstance(const std::string& app) {
    std::lock_guard<std::mutex> lock(_instance_mutex);
    auto it = instances.find(app);
    if (it != instances.end()) {
        return it->second.lock();
    }
    return nullptr;
}
bool isCodecSupported(CodecId c) {
    if (c < 0 || c >= CodecMax || getTrackType(c) != TrackAudio) {
        return false;
    }
#ifndef ENABLE_FFMPEG
    return c == CodecG711A || c == CodecG711U || c == CodecL16;
#else
    return c == CodecG711A || c == CodecG711U || c == CodecOpus || c == CodecL16;
#endif
}

AudioMixer::Ptr AudioMixer::getOrCreate(const std::string& app, int max_mixer) {
    std::lock_guard<std::mutex> lock(_instance_mutex);
    Ptr mixer = getInstance(app);
    if (!mixer) {
        mixer = std::make_shared<AudioMixer>(max_mixer);
        instances[app] = mixer;
    }
    return mixer;
}

RtpPacket::Ptr AudioMixer::cloneRtp(const RtpPacket::Ptr &rtp) {
    if (!rtp || rtp->codec_id < 0 || rtp->codec_id >= CodecMax || !_rtp_gen[rtp->codec_id]) {
        return nullptr;
    }
    auto packet = _rtp_gen[rtp->codec_id]->makeRtp(
        TrackAudio, rtp->getPayload(), rtp->getPayloadSize(), rtp->getHeader()->mark, rtp->ntp_stamp);
    packet->codec_id = rtp->codec_id;
    return packet;
}

AudioMixer::AudioMixer(int max_mixer) : _max_mixer(max_mixer) {
    CodecId c[] = {CodecG711A, CodecG711U, CodecOpus, CodecL16};
    for (auto codec : c) {
        const int channels = codec == CodecOpus ? 2 : 1;
        _cfg[codec] = std::make_shared<AudioTrackImp>(codec, getAudioSampleRate(codec), channels, 16);
        _rtp_gen[codec] = std::make_shared<RtpInfo>(10, 1000, _cfg[codec]->getAudioSampleRate(),
                                                    getAudioPayloadType(codec, *_cfg[codec]), 0, TrackAudio);
    }
}

void AudioMixer::inputFrame(const std::string& name, const RtpPacket::Ptr &rtp) {
    if (name.empty() || !rtp || !isCodecSupported(rtp->codec_id)) {
        return;
    }
    auto &frames = _frames[name];
    frames.push_back(rtp);
    while (frames.size() > 10) {
        frames.pop_front();
    }
    if (_ticker.elapsedTime() >= _frame_ms) {
        _ticker.resetTime();
        // Process audio frames every 20ms
        mix();
    }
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

    if (mixed_frames.empty()) {
        return;
    }
    // 取最大采样率
    int dst_sample_rate = 8000;
    for (auto &mi : mixed_frames) {
        if (mi.frame->sample_rate > dst_sample_rate) {
            dst_sample_rate = mi.frame->sample_rate;
        }
    }
    std::vector<int32_t> mixed_accumulator(dst_sample_rate * _frame_ms / 1000);
    for (auto &mi : mixed_frames) {
        DecFunc(mi.frame, mi.samples, dst_sample_rate);
        for (size_t i = 0; i < mi.samples.size(); ++i) {
            mixed_accumulator[i] += mi.samples[i];
        }
    }

    for (auto &output : _out_funcs) {
        std::vector<int16_t> output_samples(mixed_accumulator.size());
        bool has_source = false;
        for (size_t i = 0; i < mixed_accumulator.size(); ++i) {
            int32_t sample = mixed_accumulator[i];
            for (const auto &mi : mixed_frames) {
                if (mi.name == output.first) {
                    if (i < mi.samples.size()) {
                        sample -= mi.samples[i];
                    }
                    has_source = true;
                }
            }
            output_samples[i] = static_cast<int16_t>((std::max)(-32768, (std::min)(32767, sample)));
        }

        if (output_samples.empty()) {
            continue;
        }

        RtpPacket::Ptr packet;
        if (mixed_frames.size() == 1 && !has_source &&
            mixed_frames.front().frame->codec_id == output.second.second) {
            packet = cloneRtp(mixed_frames.front().frame);
        } else {
            packet = EncFunc(output_samples, output.second.second);
        }
        if (packet) {
            output.second.first(packet);
        }
    }
}

RtpPacket::Ptr AudioMixer::EncFunc(const std::vector<int16_t>& samples, CodecId codec) {
    if (samples.empty() || !isCodecSupported(codec) || !_rtp_gen[codec]) {
        return nullptr;
    }
    RtpPacket::Ptr ret;
    uint8_t* data = nullptr;
    switch (codec)
    {
    case CodecG711A:
        ret = _rtp_gen[codec]->makeRtp(TrackAudio, nullptr, samples.size(), false, _ticker.createdTime());
        data = ret->getPayload();
        for (size_t i = 0; i < samples.size(); ++i) {
            data[i] = linear_to_alaw(samples[i]);
        }
        break;
    case CodecG711U:
        /* code */
        ret = _rtp_gen[codec]->makeRtp(TrackAudio, nullptr, samples.size(), false, _ticker.createdTime());
        data = ret->getPayload();
        for (size_t i = 0; i < samples.size(); ++i) {
            data[i] = linear_to_ulaw(samples[i]);
        }
        break;
    case CodecL16: {
        auto output_samples = resample(samples, 8000, getAudioSampleRate(codec));
        ret = _rtp_gen[codec]->makeRtp(TrackAudio, nullptr, output_samples.size() * sizeof(int16_t), false, _ticker.createdTime());
        data = ret->getPayload();
        for (size_t i = 0; i < output_samples.size(); ++i) {
            const auto sample = static_cast<uint16_t>(output_samples[i]);
            data[i * 2] = static_cast<uint8_t>(sample >> 8);
            data[i * 2 + 1] = static_cast<uint8_t>(sample);
        }
        break;
    }
    default:{
#ifdef ENABLE_FFMPEG
        auto enc = _enc[codec];
        if (!enc) {
            enc = std::make_shared<FFmpegEncoder>(_cfg[codec]);
            _enc[codec] = enc;
        }
        enc->setOnEncode([&ret, this](const Frame::Ptr &frame) {
            if (frame) {
                ret = _rtp_gen[frame->getCodecId()]->makeRtp(TrackAudio, frame->data(), frame->size(), false, frame->pts());
                ret->codec_id = frame->getCodecId();
            }
        });
        auto frame = FFmpegFrame::alloc();
        FFmpegFrame::initAudio(frame.get(), 1, 8000, AV_SAMPLE_FMT_S16);
        frame->nb_samples = static_cast<int>(samples.size());
        frame->pts = _ticker.createdTime();
        if (av_frame_get_buffer(frame.get(), 0) < 0) {
            return nullptr;
        }
        memcpy(frame->data[0], samples.data(), samples.size() * sizeof(int16_t));
        enc->inputFrame(frame, false);
#endif
        break;
        }
    }
    if (ret) {
        ret->codec_id = codec;
    }
    return ret;
}

int AudioMixer::DecFunc(RtpPacket::Ptr rtp, std::vector<int16_t>& samples, int sample_rate) {
    if (!rtp || !isCodecSupported(rtp->codec_id)) {
        return 0;
    }
    uint8_t* data = rtp->getPayload();
    int size = rtp->getPayloadSize();
    switch (rtp->codec_id) {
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
        case CodecL16: {
            const auto sample_count = static_cast<size_t>(size / 2);
            samples.resize(sample_count);
            for (size_t i = 0; i < sample_count; ++i) {
                samples[i] = static_cast<int16_t>((data[i * 2] << 8) | data[i * 2 + 1]);
            }
            samples = resample(samples, rtp->sample_rate ? rtp->sample_rate : getAudioSampleRate(rtp->codec_id), sample_rate);
            break;
        }
        default:{
#if defined(ENABLE_FFMPEG)
            auto dec = _dec[rtp->codec_id];
            if (!dec) {
                dec = std::make_shared<FFmpegDecoder>(_cfg[rtp->codec_id]);
                _dec[rtp->codec_id] = dec;
            }
            dec->setOnDecode([this, &samples, codec = rtp->codec_id, sample_rate](const FFmpegFrame::Ptr &frame) {
                if (frame && frame->nb_samples > 0 && frame->sample_rate != sample_rate) {
                    if (!_swr[codec]) {
#if LIBAVCODEC_VERSION_INT >= FF_CODEC_VER_7_1
                        AVChannelLayout mono_layout = AV_CHANNEL_LAYOUT_MONO;
                        _swr[codec].reset(new FFmpegSwr(AV_SAMPLE_FMT_S16, &mono_layout, sample_rate));
#else
                        _swr[codec].reset(new FFmpegSwr(AV_SAMPLE_FMT_S16, 1, AV_CH_LAYOUT_MONO, sample_rate));
#endif
                    }
                    auto converted = _swr[codec]->inputFrame(frame);
                    if (converted && converted->nb_samples > 0) {
                        const auto old_size = samples.size();
                        samples.resize(old_size + converted->nb_samples);
                        memcpy(samples.data() + old_size, converted->data[0], converted->nb_samples * sizeof(int16_t));
                    }
                }
            });
            if (dec) {
                auto frame = Factory::getFrameFromPtr(rtp->codec_id, (const char*)data, size, rtp->getStampMS(), rtp->getStampMS());
                dec->inputFrame(frame, false, false);
            }
#else
            samples.clear();
#endif
            break;
        }
    }
    return 0;
}

} // namespace mediakit