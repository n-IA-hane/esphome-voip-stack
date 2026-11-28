// Commit the real SipTransport audio configuration into its existing video
// child. No SIP/RTP socket or ESP task is created by this offline test.
#include "sip_transport.h"
#include "transport_host_sdk.h"
using namespace esphome::voip_stack;

struct Video : VideoRtpSession {
  Video():VideoRtpSession(false) {running_=true;sender_running_=true;send_enabled_=true;}
  bool disabled()const{return audio_pacing_state_.load()==AudioPacingState::DISABLED;}
  bool paced()const{return audio_pacing_state_.load()==AudioPacingState::ACTIVE;}
  bool next(){return wait_for_audio_pacing_();}
};
struct Phone : SipTransport {
  Phone():SipTransport(5060,40000,1200,"",false){video_session_=std::make_unique<Video>();}
  Video &video(){return static_cast<Video&>(*video_session_);}
  void commit(bool send,bool receive,bool valid=true) {
    AudioFormat pcm;pcm.sample_rate=16000;pcm.frame_ms=20;
    if(!valid)pcm.sample_rate=0;
    commit_audio_config_(pcm,pcm,96,96,nullptr,send,receive);
    assert(audio_send_enabled_.load()==(send&&valid));
  }
};
int main() {
  {
    Phone phone;auto &video=phone.video();
    phone.commit(true,true);video.notify_audio_packet_sent();assert(video.paced());
    // A committed remote sendonly direction permits only local audio RX.
    phone.commit(false,true);assert(video.disabled());
    video.notify_audio_packet_sent();assert(video.disabled());
    for(unsigned i=0;i<64;++i)assert(video.next());
    phone.commit(false,false);assert(video.disabled());  // Remote inactive.
    phone.commit(true,true);assert(!video.disabled()&&!video.paced());
    for(unsigned i=0;i<64;++i)assert(video.next());
    video.notify_audio_packet_sent();assert(video.paced());
    phone.commit(true,false);assert(video.paced());  // An unchanged TX preserves pacing.
    phone.commit(true,true,false);assert(video.disabled());
    video.request_stop();assert(!video.next());
  }
  assert(scheduler_creations==0&&video_probe::tasks==0);
  assert(video_probe::allocated==video_probe::freed);
}
