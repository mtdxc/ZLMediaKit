/*
 * Copyright (c) 2016-present The ZLMediaKit project authors. All Rights Reserved.
 *
 * This file is part of ZLMediaKit(https://github.com/ZLMediaKit/ZLMediaKit).
 *
 * Use of this source code is governed by MIT-like license that can be found in the
 * LICENSE file in the root of the source tree. All contributing project authors
 * may be found in the AUTHORS file in the root of the source tree.
 */

#include "WebRtcPlayer.h"
#include <stdexcept>

#include "Common/config.h"
#include "Extension/Factory.h"
#include "Util/base64.h"
#include "ext-codec/H265.h"

using namespace std;
using namespace toolkit;

namespace mediakit {

namespace Rtc {
#define RTC_FIELD "rtc."
const string kBfilter = RTC_FIELD "bfilter";
static onceToken token([]() { mINI::Instance()[kBfilter] = 0; });
} // namespace Rtc

H264BFrameFilter::H264BFrameFilter()
    : _last_seq(0)
    , _last_stamp(0)
    , _first_packet(true) {}

RtpPacket::Ptr H264BFrameFilter::processPacket(const RtpPacket::Ptr &packet, CodecId codec) {
    if (!packet) {
        return nullptr;
    }

    if ((codec == CodecH264 && isH264BFrame(packet)) || (codec == CodecH265 && isH265BFrame(packet))) {
        return nullptr;
    }

    auto cur_stamp = packet->getStamp();
    auto cur_seq = packet->getSeq();

    if (_first_packet) {
        _first_packet = false;
        _last_seq = cur_seq;
        _last_stamp = cur_stamp;
    }

    // 处理时间戳连续性问题
    if (cur_stamp < _last_stamp) {
        return nullptr;
    }
    _last_stamp = cur_stamp;

    // 处理 seq 连续性问题
    if (cur_seq > _last_seq + 4) {
        RtpHeader *header = packet->getHeader();
        _last_seq = (_last_seq + 1) & 0xFFFF;
        header->seq = htons(_last_seq);
    }

    return packet;
}

bool H264BFrameFilter::isH264BFrame(const RtpPacket::Ptr &packet) const {
    uint8_t *payload = packet->getPayload();
    size_t payload_size = packet->getPayloadSize();

    if (payload_size < 1) {
        return false;
    }

    uint8_t nal_unit_type = payload[0] & 0x1F;
    switch (nal_unit_type) {
        case 24: // STAP-A
            return handleStapA(payload, payload_size);
        case 28: // FU-A
            return handleFua(payload, payload_size);
        default:
            if (nal_unit_type < 24) {
                return isBFrameByNalType(nal_unit_type, payload + 1, payload_size - 1);
            }
            return false;
    }
}

bool H264BFrameFilter::isH265BFrame(const RtpPacket::Ptr &packet) const {
    const uint8_t *payload = packet->getPayload();
    size_t payload_size = packet->getPayloadSize();

    if (payload_size < 2) {
        return false;
    }

    uint8_t nal_unit_type = H265_TYPE(payload[0]);
    switch (nal_unit_type) {
        case 48: // Aggregation Packet
            return handleH265Ap(payload, payload_size);
        case 49: // Fragmentation Unit
            return handleH265Fu(payload, payload_size);
        default:
            return nal_unit_type <= 31 && isH265BFrameByNalType(nal_unit_type, payload + 2, payload_size - 2);
    }
}

bool H264BFrameFilter::handleH265Ap(const uint8_t *payload, size_t payload_size) const {
    size_t offset = 2;
    while (offset + 2 <= payload_size) {
        uint16_t nalu_size = (payload[offset] << 8) | payload[offset + 1];
        offset += 2;
        if (nalu_size < 2 || offset + nalu_size > payload_size) {
            return false;
        }
        uint8_t nal_unit_type = H265_TYPE(payload[offset]);
        if (nal_unit_type <= 31 && isH265BFrameByNalType(nal_unit_type, payload + offset + 2, nalu_size - 2)) {
            return true;
        }
        offset += nalu_size;
    }
    return false;
}

bool H264BFrameFilter::handleH265Fu(const uint8_t *payload, size_t payload_size) const {
    if (payload_size < 3 || !(payload[2] & 0x80)) {
        return false;
    }
    uint8_t nal_unit_type = payload[2] & 0x3F;
    return nal_unit_type <= 31 && isH265BFrameByNalType(nal_unit_type, payload + 3, payload_size - 3);
}

bool H264BFrameFilter::isH265BFrameByNalType(uint8_t nal_type, const uint8_t *data, size_t size) const {
    return extractH265SliceType(nal_type, data, size) == 0;
}

uint8_t H264BFrameFilter::extractH265SliceType(uint8_t nal_type, const uint8_t *data, size_t size) const {
    if (size < 1 || getBit(data, 0) == 0) {
        return 0xFF;
    }

    size_t bitPos = 1;
    if (nal_type >= 16 && nal_type <= 23) {
        if (bitPos >= size * 8) {
            return 0xFF;
        }
        ++bitPos;
    }
    if (decodeExpGolomb(data, size, bitPos) < 0) {
        return 0xFF;
    }
    int slice_type = decodeExpGolomb(data, size, bitPos);
    return slice_type >= 0 && slice_type <= 2 ? static_cast<uint8_t>(slice_type) : 0xFF;
}

bool H264BFrameFilter::handleStapA(const uint8_t *payload, size_t payload_size) const {
    size_t offset = 1;
    while (offset + 2 <= payload_size) {
        uint16_t nalu_size = (payload[offset] << 8) | payload[offset + 1];
        offset += 2;
        if (offset + nalu_size > payload_size || nalu_size < 1) {
            return false;
        }
        uint8_t original_nal_type = payload[offset] & 0x1F;
        if (original_nal_type < 24) {
            if (isBFrameByNalType(original_nal_type, payload + offset + 1, nalu_size - 1)) {
                return true;
            }
        }
        offset += nalu_size;
    }
    return false;
}

bool H264BFrameFilter::handleFua(const uint8_t *payload, size_t payload_size) const {
    if (payload_size < 2) {
        return false;
    }
    uint8_t fu_header = payload[1];
    uint8_t original_nal_type = fu_header & 0x1F;
    bool start_bit = fu_header & 0x80;
    if (start_bit) {
        return isBFrameByNalType(original_nal_type, payload + 2, payload_size - 2);
    }
    return false;
}

bool H264BFrameFilter::isBFrameByNalType(uint8_t nal_type, const uint8_t *data, size_t size) const {
    if (size < 1) {
        return false;
    }

    if (nal_type != NAL_NIDR && nal_type != NAL_PARTITION_A && nal_type != NAL_PARTITION_B && nal_type != NAL_PARTITION_C) {
        return false;
    }

    uint8_t slice_type = extractSliceType(data, size);
    return slice_type == H264SliceTypeB || slice_type == H264SliceTypeB1;
}

int H264BFrameFilter::decodeExpGolomb(const uint8_t *data, size_t size, size_t &bitPos) const {
    if (bitPos >= size * 8)
        return -1;

    int leadingZeroBits = 0;
    while (bitPos < size * 8 && !getBit(data, bitPos++)) {
        leadingZeroBits++;
    }

    int result = (1 << leadingZeroBits) - 1;
    for (int i = 0; i < leadingZeroBits; i++) {
        if (bitPos < size * 8) {
            result += getBit(data, bitPos++) << (leadingZeroBits - i - 1);
        }
    }

    return result;
}

int H264BFrameFilter::getBit(const uint8_t *data, size_t pos) const {
    size_t byteIndex = pos / 8;
    size_t bitOffset = pos % 8;
    uint8_t byte = data[byteIndex];
    return (byte >> (7 - bitOffset)) & 0x01;
}

uint8_t H264BFrameFilter::extractSliceType(const uint8_t *data, size_t size) const {
    size_t bitPos = 0;
    int first_mb_in_slice = decodeExpGolomb(data, size, bitPos);
    int slice_type = decodeExpGolomb(data, size, bitPos);

    if (slice_type >= 0 && slice_type <= 9) {
        return static_cast<uint8_t>(slice_type);
    }
    return -1;
}

WebRtcPlayer::Ptr WebRtcPlayer::create(const EventPoller::Ptr &poller,
                                       const RtspMediaSource::Ptr &src,
                                       const MediaInfo &info,
                                       WebRtcTransport::Role role,
                                       WebRtcTransport::SignalingProtocols signaling_protocols) {
    WebRtcPlayer::Ptr ret(new WebRtcPlayer(poller, src, info), [](WebRtcPlayer *ptr) {
        ptr->onDestory();
        delete ptr;
    });
    ret->setRole(role);
    ret->setSignalingProtocols(signaling_protocols);
    ret->onCreate();
    return ret;
}

WebRtcPlayer::WebRtcPlayer(const EventPoller::Ptr &poller,
                           const RtspMediaSource::Ptr &src,
                           const MediaInfo &info) : WebRtcTransportImp(poller) {
    _media_info = info;
    _play_src = src;
    CHECK(src);

    GET_CONFIG(bool, direct_proxy, Rtsp::kDirectProxy);
    _send_config_frames_once = direct_proxy;

    GET_CONFIG(bool, enable, Rtc::kBfilter);
    _bfliter_flag = enable;
    _video_codec = CodecInvalid;
    _bfilter = std::make_shared<H264BFrameFilter>();
}

void WebRtcPlayer::setSrc(const RtspMediaSource::Ptr &playSrc) {
    _play_src = playSrc;
    playSrc->pause(false);
    clearSendRtpMap();
    _reader = playSrc->getRing()->attach(getPoller(), true);
    weak_ptr<WebRtcPlayer> weak_self = static_pointer_cast<WebRtcPlayer>(shared_from_this());
    weak_ptr<Session> weak_session = static_pointer_cast<Session>(getSession());
    _reader->setGetInfoCB([weak_session]() {
        Any ret;
        ret.set(static_pointer_cast<Session>(weak_session.lock()));
        return ret;
    });
    _reader->setReadCB([weak_self](const RtspMediaSource::RingDataType &pkt) {
        auto strong_self = weak_self.lock();
        if (!strong_self) {
            return;
        }

        if (strong_self->_send_config_frames_once && !pkt->empty() && strong_self->recvVideo()) {
            const auto &first_rtp = pkt->front();
            strong_self->sendConfigFrames(first_rtp);
            strong_self->_send_config_frames_once = false;
        }

        size_t i = 0;
        pkt->for_each([&](const RtpPacket::Ptr &rtp) {
            switch (rtp->type) {
            case TrackVideo:
                if (!strong_self->recvVideo()) {
                    break;
                }
                if (strong_self->_bfliter_flag && strong_self->_bfilter->isSupportCodec(strong_self->_video_codec)) {
                    auto rtp_filter = strong_self->_bfilter->processPacket(rtp, strong_self->_video_codec);
                    if (rtp_filter) {
                        strong_self->onSendRtp(rtp_filter, ++i == pkt->size());
                    }
                }
                else{
                    strong_self->onSendRtp(rtp, ++i == pkt->size());
                }
                break;
            case TrackAudio:
                if (!strong_self->recvAudio()) {
                    break;
                }
                strong_self->onSendRtp(rtp, ++i == pkt->size());
                break;
            default:
                break;
            }
        });
    });
    _reader->setDetachCB([weak_self]() {
        auto strong_self = weak_self.lock();
        if (!strong_self) {
            return;
        }
        strong_self->onShutdown(SockException(Err_shutdown, "rtsp ring buffer detached"));
    });

    _reader->setMessageCB([weak_self](const toolkit::Any &data) {
        auto strong_self = weak_self.lock();
        if (!strong_self) {
            return;
        }
        if (data.is<Buffer>()) {
            auto &buffer = data.get<Buffer>();
            // PPID 51: 文本string  [AUTO-TRANSLATED:69a8cf81]
            // PPID 51: Text string
            // PPID 53: 二进制  [AUTO-TRANSLATED:faf00c3e]
            // PPID 53: Binary
            strong_self->sendDatachannel(0, 51, buffer.data(), buffer.size());
        } else {
            WarnL << "Send unknown message type to webrtc player: " << data.type_name();
        }
    });
}

void WebRtcPlayer::subsMedia(int slot, std::string name, TrackType type) {
    MediaInfo info = _media_info;
    info.stream = name;
    _type = type;
    InfoL << _media_info.shortUrl() << " receive slot " << slot << " with name " << name << " type " << (int)type;
    std::weak_ptr<WebRtcPlayer> weak_self = std::static_pointer_cast<WebRtcPlayer>(shared_from_this());
    MediaSource::findAsync(info, getSession(), [weak_self, slot, type](const MediaSource::Ptr &src) {
        if (!src) return ;
        auto strong_self = weak_self.lock();
        if (!strong_self) {
            return;
        }
        strong_self->setSrc(std::dynamic_pointer_cast<RtspMediaSource>(src));
    });
}

void WebRtcPlayer::onStartWebRTC() {
    auto playSrc = _play_src.lock();
    if (!playSrc) {
        onShutdown(SockException(Err_shutdown, "rtsp media source was shutdown"));
        return;
    }
    WebRtcTransportImp::onStartWebRTC();
    setOriginRtpSdp(playSrc->getSdp());

    if (canSendRtp()) {
        setSrc(playSrc);
    }
}

void WebRtcPlayer::onDestory() {
    auto duration = getDuration();
    auto bytes_usage = getBytesUsage();
    // 流量统计事件广播  [AUTO-TRANSLATED:6b0b1234]
    // Traffic statistics event broadcast
    GET_CONFIG(uint32_t, iFlowThreshold, General::kFlowThreshold);
    if (_reader && getSession()) {
        WarnL << "RTC播放器(" << _media_info.shortUrl() << ")结束播放,耗时(s):" << duration;
        if (bytes_usage >= iFlowThreshold * 1024) {
            NOTICE_EMIT(BroadcastFlowReportArgs, Broadcast::kBroadcastFlowReport, _media_info, bytes_usage, duration, true, *getSession());
        }
    }
    WebRtcTransportImp::onDestory();
}

void WebRtcPlayer::onRtcConfigure(RtcConfigure &configure) const {
    auto playSrc = _play_src.lock();
    if (!playSrc) {
        return;
    }
    WebRtcTransportImp::onRtcConfigure(configure);
    // 这是播放  [AUTO-TRANSLATED:d93c019e]
    // This is playing
    configure.audio.direction = configure.video.direction = RtpDirection::sendonly;
    configure.setPlayRtspInfo(playSrc->getSdp());
}

void WebRtcPlayer::sendConfigFrames(const RtpPacket::Ptr &packet) {
    auto play_src = _play_src.lock();
    if (!play_src) {
        return;
    }
    SdpParser parser(play_src->getSdp());
    auto video_sdp = parser.getTrack(TrackVideo);
    if (!video_sdp) {
        return;
    }
    auto video_track = dynamic_pointer_cast<VideoTrack>(Factory::getTrackBySdp(video_sdp));
    if (!video_track) {
        return;
    }
    _video_codec = video_track->getCodecId();
    auto frames = video_track->getConfigFrames();
    if (frames.empty()) {
        return;
    }
    auto encoder = mediakit::Factory::getRtpEncoderByCodecId(video_track->getCodecId(), 0);
    if (!encoder) {
        return;
    }

    GET_CONFIG(uint32_t, video_mtu, Rtp::kVideoMtuSize);
    encoder->setRtpInfo(packet->getSSRC(), video_mtu, packet->sample_rate, packet->getHeader()->pt, packet->data()[1], packet->track_index);

    auto seq = packet->getSeq() - frames.size();
    for (const auto &frame : frames) {
        RtpPacket::Ptr rtp;
        try {
            rtp = encoder->getRtpInfo().makeRtp(TrackVideo, frame->data() + frame->prefixSize(), frame->size() - frame->prefixSize(), false, 0);
        } catch (const std::length_error &ex) {
            WarnL << "Skipping oversized WebRTC config frame: " << ex.what();
            ++seq;
            continue;
        }
        auto header = rtp->getHeader();
        header->seq = htons(seq++);
        header->stamp = htonl(packet->getStamp());
        rtp->ntp_stamp = packet->getStampMS(true);
        onSendRtp(rtp, false);
    }
}

}// namespace mediakit