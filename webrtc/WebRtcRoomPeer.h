#include "WebRtcPusher.h"
#include "Rtsp/RtspMediaSource.h"
#include "AudioMixer.h"
namespace mediakit {

class WebRtcRoomPeer : public WebRtcPusher {
public:
    using Ptr = std::shared_ptr<WebRtcRoomPeer>;
    static Ptr create(const toolkit::EventPoller::Ptr &poller, const RtspMediaSource::Ptr &src,
                      const std::shared_ptr<void> &ownership, const MediaInfo &info, const ProtocolOption &option,
                      WebRtcTransport::Role role, WebRtcTransport::SignalingProtocols signaling_protocols){
        WebRtcRoomPeer::Ptr pusher(new WebRtcRoomPeer(poller, src, ownership, info, option), [](WebRtcRoomPeer *ptr) {
            ptr->onDestory();
            delete ptr;
        });

        pusher->setRole(role);
        pusher->setSignalingProtocols(signaling_protocols);
        pusher->onCreate();
        return pusher;
    }

    void onRtcConfigure(RtcConfigure &configure) const override;
    int getVideoRecvSlots() const { return video_recv_slots_; }
    int getAudioRecvSlots() const { return audio_recv_slots_; }
    void setRecvSlots(int audio_slots, int video_slots) {
        audio_recv_slots_ = audio_slots;
        video_recv_slots_ = video_slots;
    }
    void subsMedia(int slot, std::string name, TrackType type) override;
    void onRecvRtp(MediaTrack &track, const std::string &rid, RtpPacket::Ptr rtp) override;
protected:
    WebRtcRoomPeer(const toolkit::EventPoller::Ptr &poller, const RtspMediaSource::Ptr &src,
                 const std::shared_ptr<void> &ownership, const MediaInfo &info, const ProtocolOption &option) 
                 : WebRtcPusher(poller, src, ownership, info, option) {}
    ~WebRtcRoomPeer();
    int video_recv_slots_ = 1;
    int audio_recv_slots_ = 1;
    std::vector<RtspMediaSource::RingType::RingReader::Ptr> _readers;
    AudioMixer::Ptr _audio_mixer;
};

} // namespace mediakit