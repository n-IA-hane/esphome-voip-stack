"""Production RTP teardown must finish even when its socket wake is lost."""

import subprocess

import pytest

from test_dtmf_worker_runtime import SOURCE, worker_source


def stop_source():
    code = worker_source().split("int main(", 1)[0]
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
 assert(argc==2);lose_wake=std::string(argv[1])=="lost";
 SipTransport dut;dut.audio.frame_ms=10;dut.audio.sample_rate=48000;
 dut.audio_receive_enabled_=false;dut.audio_send_enabled_=true;
 dut.offer_rx_formats_.count=1;dut.offer_rx_formats_.formats[0]=dut.audio;
 assert(dut.negotiated_rx_payloads_.add(96,dut.audio));
 dut.rtp_socket_=socket(AF_INET,SOCK_DGRAM,0);assert(dut.rtp_socket_>=0);
 dut.rtp_port_=bind_udp(dut.rtp_socket_);const auto port=dut.rtp_port_;
 std::thread worker([&]{dut.rtp_task_();});
 const auto start=millis();
 while(!select_entered&&millis()-start<1000)std::this_thread::sleep_for(std::chrono::milliseconds(1));
 assert(select_entered);
 {LockGuard lock(dut.media_lifecycle_mutex_);dut.request_audio_path_stop_locked_();dut.rtp_task_terminate_=true;}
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
 worker.join();
 assert(dut.rtp_socket_==-1&&dut.rtp_task_quiesced_&&dut.quiescent==1);
 assert(dut.media_lifecycle_phase_==SipTransport::MediaLifecyclePhase::IDLE);
 if(lose_wake)assert(lost_wakes==1);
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


@pytest.mark.parametrize("wake", ["lost", "normal"])
def test_mic_only_stop_completes_without_incoming_audio(stop_binary, wake):
    run = subprocess.run([str(stop_binary), wake], capture_output=True, text=True, timeout=3)
    assert run.returncode == 0, run.stdout + run.stderr
