"""Production RTP teardown must finish even when its socket wake is lost."""

import subprocess

import pytest

from production_sip_source import read_production_source
from test_dtmf_worker_runtime import SOURCE, worker_source
from test_refer_dialog_runtime import block


def stop_source():
    code = worker_source().split("int main(", 1)[0]
    # Model the parked FreeRTOS task as a blocking notification. The first
    # call is already active. The second must wake exactly the same worker.
    code = code.replace("unsigned ulTaskNotifyTake(int,unsigned){return 1;}\nvoid xTaskNotifyGive(void*){}", r"""
#include <condition_variable>
#include <fcntl.h>
std::condition_variable cv;
std::mutex notification_mutex;
bool notified=true;
unsigned ulTaskNotifyTake(int,unsigned){
 std::unique_lock lock(notification_mutex);
 cv.wait(lock,[]{return notified;});
 notified=false;return 1;
}
void xTaskNotifyGive(void*){
 LockGuard lock(notification_mutex);notified=true;cv.notify_one();
}
constexpr unsigned kRtpSocketRxBufferBytes=65536;
""")
    code = code.replace("MediaLifecyclePhase {IDLE,ACTIVE", "MediaLifecyclePhase {IDLE,PREPARED,ACTIVE")
    code = code.replace("struct SipTransport {", """struct SipTransport {
 std::atomic<bool> running_{true},transport_stopping_{false};
 bool bind_udp_(int*,uint16_t,const char*);
 void reset_rtp_latch_();void open_media_session_();
 bool start_audio_path();bool prepare_media_path_locked_();bool commit_media_path_locked_();""", 1)
    transport = read_production_source(SOURCE / "sip_transport.cpp")
    for signature in ("bool SipTransport::bind_udp_(", "void SipTransport::reset_rtp_latch_(",
                      "void SipTransport::open_media_session_(", "bool SipTransport::start_audio_path(",
                      "bool SipTransport::prepare_media_path_locked_(", "bool SipTransport::commit_media_path_locked_("):
        code += block(transport, signature) + "\n"
    marker = "bool SipTransport::can_send_dtmf_locked_("
    offset = code.index(marker)
    code = code[:offset] + r'''
std::atomic<bool> lose_wake{false}, select_entered{false};
std::atomic<unsigned> lost_wakes{0};
ssize_t stop_sendto(int fd,const void*buf,size_t len,int flags,const sockaddr*dest,socklen_t size){
 if(lose_wake&&len==1){++lost_wakes;errno=ENOBUFS;return -1;}
 return ::sendto(fd,buf,len,flags,dest,size);
}
int stop_shutdown(int fd,int how){
 if(lose_wake){errno=EOPNOTSUPP;return -1;}
 return ::shutdown(fd,how);
}
int stop_select(int n,fd_set*r,fd_set*w,fd_set*e,timeval*t){
 select_entered=true;return ::select(n,r,w,e,t);
}
#define sendto stop_sendto
#define shutdown stop_shutdown
#define select stop_select
''' + code[offset:]
    return code + r'''
#undef select
#undef sendto
#undef shutdown
int main(int argc,char**argv){
 assert(argc==2);const bool redial=std::string(argv[1])=="redial";
 lose_wake=redial||std::string(argv[1])=="lost";
 SipTransport dut;dut.audio.frame_ms=10;dut.audio.sample_rate=48000;
 dut.audio_receive_enabled_=false;dut.audio_send_enabled_=true;
 dut.offer_rx_formats_.count=1;dut.offer_rx_formats_.formats[0]=dut.audio;
 assert(dut.negotiated_rx_payloads_.add(96,dut.audio));
 dut.negotiated_rx_payloads_.prepare_pcm_limits(dut.offer_rx_formats_);
 dut.rtp_socket_=socket(AF_INET,SOCK_DGRAM,0);assert(dut.rtp_socket_>=0);
 dut.rtp_port_=bind_udp(dut.rtp_socket_);const auto port=dut.rtp_port_;
 // Reserve the peer while the first RTP socket still owns its port.
 int peer=-1;
 if(redial){
  peer=socket(AF_INET,SOCK_DGRAM,0);assert(peer>=0);
  dut.remote_rtp_port_=bind_udp(peer);
 }
 std::thread worker([&]{dut.rtp_task_();});
 const auto start=millis();
 while(!select_entered&&millis()-start<1000)std::this_thread::sleep_for(std::chrono::milliseconds(1));
 assert(select_entered);
 {LockGuard lock(dut.media_lifecycle_mutex_);dut.request_audio_path_stop_locked_();dut.rtp_task_terminate_=!redial;}
 const auto stop=millis();
 while(!dut.rtp_task_quiesced_&&millis()-stop<350)std::this_thread::sleep_for(std::chrono::milliseconds(1));
 const bool completed=dut.rtp_task_quiesced_;
 const auto elapsed=millis()-stop;
 // Rescue only a failing candidate, so the regression never leaves a worker blocked.
 if(!completed){
  int rescue=socket(AF_INET,SOCK_DGRAM,0);assert(rescue>=0);
  sockaddr_in target{};target.sin_family=AF_INET;target.sin_addr.s_addr=htonl(INADDR_LOOPBACK);target.sin_port=htons(port);
  uint8_t wake=1;assert(sendto(rescue,&wake,1,0,reinterpret_cast<sockaddr*>(&target),sizeof(target))==1);close(rescue);
 }
 if(redial&&completed){
  // Reading under the lifecycle lock also waits for the completion callback.
  {LockGuard lock(dut.media_lifecycle_mutex_);
   assert(dut.rtp_socket_==-1&&dut.quiescent==1);
   assert(dut.media_lifecycle_phase_==SipTransport::MediaLifecyclePhase::IDLE);}
  select_entered=false;lose_wake=false;
  dut.open_media_session_();
  assert(dut.start_audio_path());
  const auto restart=millis();
  while(!select_entered&&millis()-restart<1000)std::this_thread::sleep_for(std::chrono::milliseconds(1));
  assert(select_entered&&dut.rtp_running_&&!dut.rtp_task_quiesced_);
  int16_t pcm[480];std::fill_n(pcm,480,1357);
  dut.send_audio_frame(reinterpret_cast<const uint8_t*>(pcm),sizeof(pcm));
  fd_set readers;FD_ZERO(&readers);FD_SET(peer,&readers);timeval timeout{1,0};
  assert(select(peer+1,&readers,nullptr,nullptr,&timeout)==1);
  uint8_t packet[1600];sockaddr_in sender{};socklen_t size=sizeof(sender);
  assert(recvfrom(peer,packet,sizeof(packet),0,reinterpret_cast<sockaddr*>(&sender),&size)==972);
  assert(ntohs(sender.sin_port)==port&&(packet[1]&127)==96);
  for(unsigned i=0;i<480;++i)assert(u16(packet+12+i*2)==1357);
  {LockGuard lock(dut.media_lifecycle_mutex_);dut.request_audio_path_stop_locked_();dut.rtp_task_terminate_=true;}
 }else if(redial){
  dut.rtp_task_terminate_=true;xTaskNotifyGive(dut.rtp_task_handle_);
 }
 worker.join();
 if(peer>=0)close(peer);
 assert(dut.rtp_socket_==-1&&dut.rtp_task_quiesced_&&dut.quiescent==(redial?2U:1U));
 assert(dut.media_lifecycle_phase_==SipTransport::MediaLifecyclePhase::IDLE);
 assert(lost_wakes==((lose_wake||redial)?1U:0U));
 printf("stop completed=%d elapsed_ms=%u lost_wakes=%u\n",completed,elapsed,lost_wakes.load());
 fflush(stdout);assert(completed);
}
'''


@pytest.fixture(scope="module", params=["dtmf", "no-dtmf"])
def stop_binary(tmp_path_factory, request):
    folder = tmp_path_factory.mktemp("rtp-stop")
    source = folder / "stop.cpp"
    code = stop_source()
    if request.param == "no-dtmf":
        code = code.replace("#define USE_ESPHOME_VOIP_DTMF\n", "")
        code = code.replace("#define USE_ESPHOME_VOIP_DTMF_EVENTS\n", "")
    source.write_text(code)
    binary = folder / "stop"
    built = subprocess.run([
        "g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
        "-Wno-misleading-indentation", "-g", "-fsanitize=address,undefined",
        "-fno-pie", "-no-pie", "-pthread", "-I", str(SOURCE), str(source), "-o", str(binary),
    ], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    return binary


@pytest.mark.parametrize("wake", ["lost", "normal", "redial"])
def test_mic_only_stop_completes_without_incoming_audio(stop_binary, wake):
    run = subprocess.run([str(stop_binary), wake], capture_output=True, text=True, timeout=3)
    assert run.returncode == 0, run.stdout + run.stderr
