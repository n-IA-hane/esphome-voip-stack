// The whole production video_rtp.cpp is linked. Only the RTOS semaphore is
// observed: no socket, device or ESP task is allowed in this scheduler test.
#include "video_rtp.h"
#include <cstdio>
#include <thread>
#include <sys/socket.h>

using esphome::voip_stack::VideoRtpSession;
extern "C" int __wrap_socket(int, int, int) { std::abort(); }
extern "C" ssize_t __wrap_sendto(int, const void *, size_t, int,
                                 const struct sockaddr *, socklen_t) { std::abort(); }

struct Scheduler : VideoRtpSession {
  Scheduler() : VideoRtpSession(false) {
    running_=true;sender_running_=true;send_enabled_=true;send_prepared_=true;
  }
  bool next() {return wait_for_audio_pacing_();}
  bool paced() const {return audio_pacing_state_.load()==AudioPacingState::ACTIVE;}
  void finish_burst() {
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO_JPEG
    while(audio_pacing_burst_remaining_.load()>0)assert(next());
#endif
  }
};

static void wait_blocked() {
  std::unique_lock<std::mutex> lock(pacing_probe::mutex);
  assert(pacing_probe::cv.wait_for(lock,std::chrono::seconds(2),[]{return pacing_probe::blocked;}));
}
static void clear_observation() {
  std::lock_guard<std::mutex> lock(pacing_probe::mutex);
  pacing_probe::blocked=false;
}
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO_JPEG
constexpr unsigned credits=VideoRtpSession::kVideoPacketsPerAudioCredit;
#else
constexpr unsigned credits=1;
#endif
static void audio_credit(Scheduler &owner) {
  owner.finish_burst();
  owner.notify_audio_packet_sent();assert(owner.paced());
  for(unsigned i=0;i<credits;++i)assert(owner.next());
}

int main(int argc,char **argv) {
  assert(argc==2);const std::string mode=argv[1];
  {
    Scheduler owner;
    owner.set_audio_send_enabled(true);
    for(unsigned i=0;i<credits*2;++i)assert(owner.next());
    assert(!owner.paced());
    audio_credit(owner);
    if(mode=="disable-before-wait") {
      // Disable after the decision to wait but before the semaphore take.
      // Publishing state then Give must preserve this wakeup as well.
      pacing_probe::before_wait=[&]{owner.set_audio_send_enabled(false);};
      assert(owner.next());pacing_probe::before_wait={};
    } else {
      clear_observation();std::atomic<bool> returned{false};bool result=false;
      std::thread worker([&]{result=owner.next();returned=true;});
      wait_blocked();assert(!returned);
      if(mode=="stop")owner.request_stop();
      else if(mode=="video-disable")assert(owner.request_send_direction(false));
      else if(mode=="audio-resume")owner.notify_audio_packet_sent();
      else {assert(mode=="disable-blocked");owner.set_audio_send_enabled(false);}
      worker.join();assert(returned);
      assert(result==(mode!="stop"&&mode!="video-disable"));
      if(mode=="audio-resume") {
        for(unsigned i=1;i<credits;++i)assert(owner.next());
        clear_observation();returned=false;
        std::thread stopped([&]{result=owner.next();returned=true;});
        wait_blocked();owner.request_stop();stopped.join();assert(returned&&!result);
      }
    }
    if(mode=="disable-blocked"||mode=="disable-before-wait") {
      assert(!owner.paced());
      // A late completion from the old audio direction cannot rearm pacing.
      owner.notify_audio_packet_sent();assert(!owner.paced());
      for(unsigned i=0;i<credits*4;++i)assert(owner.next());
      owner.set_audio_send_enabled(true);assert(!owner.paced());
      for(unsigned i=0;i<credits*2;++i)assert(owner.next());
      // Successful resumed audio restores the original bounded pacing.
      audio_credit(owner);clear_observation();bool result=true;
      std::thread worker([&]{result=owner.next();});wait_blocked();
      owner.request_stop();worker.join();assert(!result);
    }
    owner.request_stop();assert(!owner.next());
  }
  assert(video_probe::tasks==0&&video_probe::allocated==video_probe::freed);
  std::printf("PASS %s credits=%u no sockets/devices/ESP tasks\n",mode.c_str(),credits);
}
