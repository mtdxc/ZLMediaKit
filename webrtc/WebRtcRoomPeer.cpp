#include "WebRtcRoomPeer.h"
#include "Common/config.h"
using namespace toolkit;
namespace mediakit {
WebRtcRoomPeer::~WebRtcRoomPeer() {
    InfoL << _media_info.shortUrl() << " destroyed";
}

void WebRtcRoomPeer::onRtcConfigure(RtcConfigure &configure) const {
    WebRtcTransportImp::onRtcConfigure(configure);
    configure.audio.direction = configure.video.direction = RtpDirection::sendrecv;
    configure.audio.extmap[RtpExtType::ssrc_audio_level] = RtpDirection::sendonly;
    configure.audio_mline_count  = audio_recv_slots_;
    configure.video_mline_count  = video_recv_slots_;
    InfoL << _media_info.shortUrl() << " receive slots: audio " << audio_recv_slots_ << ",video " << video_recv_slots_;
}

void WebRtcRoomPeer::subsMedia(int slot, std::string name, TrackType type) {
    int maxSlots = std::max<int>(audio_recv_slots_, video_recv_slots_);
    if (slot < 0 || slot >= maxSlots || !answerSdp()) {
        return;
    }
    if (type == TrackAudio && name == "audio_mixer") {
        auto audio = _push_src->getTrack(TrackAudio);
        if (!audio) {
            return;
        }
        _audio_mixer = AudioMixer::getOrCreate(_media_info.app, slot);
        if (_audio_mixer) {
            std::weak_ptr<WebRtcRoomPeer> weak_self = std::static_pointer_cast<WebRtcRoomPeer>(shared_from_this());
            _audio_mixer->setFrameCb(_media_info.app, [weak_self](const RtpPacket::Ptr &frame) {
                auto strong_self = weak_self.lock();
                if (!strong_self) {
                    return;
                }
                strong_self->onSendRtp(frame, true);
            }, audio->getCodecId());
        }
        return ;
    }
    if (_readers.size() < maxSlots) {
        _readers.resize(maxSlots);
    }
    // Implementation for setting the receive slot with the given name and type
    MediaInfo info = _media_info;
    info.stream = name;
    InfoL << _media_info.shortUrl() << " receive slot " << slot << " with name " << name << " type " << (int)type;
    std::weak_ptr<WebRtcRoomPeer> weak_self = std::static_pointer_cast<WebRtcRoomPeer>(shared_from_this());
    MediaSource::findAsync(info, getSession(), [weak_self, slot, type](const MediaSource::Ptr &src) {
        if (!src) return ;
        auto strong_self = weak_self.lock();
        if (!strong_self) {
            return;
        }

        auto reader = std::dynamic_pointer_cast<RtspMediaSource>(src)->getRing()->attach(strong_self->getPoller(), true);
        strong_self->_readers[slot] = reader;
        strong_self->clearSendRtpMap();

        std::weak_ptr<Session> weak_session = std::static_pointer_cast<Session>(strong_self->getSession());
        reader->setGetInfoCB([weak_session]() {
            Any ret;
            ret.set(std::static_pointer_cast<Session>(weak_session.lock()));
            return ret;
        });

        reader->setReadCB([weak_self, type](const RtspMediaSource::RingDataType &pkt) {
            auto strong_self = weak_self.lock();
            if (!strong_self) {
                return;
            }
            size_t i = 0;
            pkt->for_each([&](const RtpPacket::Ptr &rtp) {
                switch (type) {
                    case TrackVideo:
                        if (rtp->type != TrackVideo) return;
                        strong_self->onSendRtp(rtp, ++i == pkt->size());
                        break;
                    case TrackAudio:
                        if (rtp->type != TrackAudio) return;
                        strong_self->onSendRtp(rtp, ++i == pkt->size());
                    break;
                    default:
                        strong_self->onSendRtp(rtp, ++i == pkt->size());
                        return;
                }
            });
        });
    });
}

void WebRtcRoomPeer::onRecvRtp(MediaTrack &track, const std::string &rid, RtpPacket::Ptr rtp) {
    // Implementation for handling received RTP packets
    WebRtcPusher::onRecvRtp(track, rid, rtp);
    if (track.media && TrackAudio == track.media->type) {
        // Handle audio RTP packets
        if (auto mixer = AudioMixer::getInstance(_media_info.app)) {
            auto ext = getExtContext().getRtpExt(RtpExtType::ssrc_audio_level);
            if (ext) {
                bool vad = false;
                auto level = ext.getAudioLevel(&vad);
                rtp->audio_level = level;
                rtp->codec_id = getCodecId(track.plan_rtp->codec);
                mixer->inputFrame(_media_info.app, rtp);
            }
        }
        // onSendRtp(rtp, true);
    }
}


} // namespace mediakit