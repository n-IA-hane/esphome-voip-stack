"""Production NOTIFY ingress retains its bounded spare between TCP records."""

import subprocess

import pytest

from production_sip_source import read_production_source
from test_mwi_transport_runtime import mwi_transport_source
from test_refer_dialog_runtime import SOURCE, block


@pytest.fixture(scope="module")
def notify_lifetime_binary(tmp_path_factory):
    folder = tmp_path_factory.mktemp("tcp-notify-lifetime")
    core = folder / "esphome/core"
    core.mkdir(parents=True)
    (core / "defines.h").write_text("")
    code = mwi_transport_source().split("int main(", 1)[0]
    code += "\n" + block(read_production_source(SOURCE / "sip_transport.cpp"),
                         "void SipTransport::accept_tcp_client_(")
    code += r'''
int blocked_fd=-1;
extern "C" ssize_t __real_send(int,const void*,size_t,int);
extern "C" ssize_t __wrap_send(int fd,const void*data,size_t size,int flags){
 if(fd==blocked_fd){errno=EAGAIN;return -1;}
 return __real_send(fd,data,size,flags);
}
int main(int argc,char**argv){
 assert(argc==2);const std::string mode=argv[1];SipTransport phone;Peer registrar(false);
 bind_account(phone,registrar);
 SipMwi::Hooks hooks;hooks.context=&phone;hooks.send=SipTransport::registration_send_view_;
 hooks.reply=SipTransport::registration_mwi_reply_;hooks.local_ip=SipTransport::registration_local_ip_;
 hooks.random=esp_random;hooks.hash=SipTransport::registration_hash_;hooks.local_port=phone.sip_port_;
 phone.mwi_.set_hooks(hooks);phone.pump_registration_mwi_(clock_ms);
 const auto subscribe=one(registrar,"SUBSCRIBE ");
 // The existing UDP call owns signaling; the NOTIFY must use the single spare.
 phone.call_id_="existing-udp-call";phone.media_active_=true;phone.active_account_=0;
 const int udp_socket=phone.sip_socket_;Peer notifier(true);
 phone.accept_tcp_client_(notifier.esp,notifier.address);
 assert(phone.inbound_tcp_flow_.socket==notifier.esp&&phone.tcp_flow_.socket<0);
 const auto notify=[&](unsigned sequence,unsigned messages){
  auto packet=notification(subscribe,sequence);
  packet.replace(packet.find("SIP/2.0/UDP"),11,"SIP/2.0/TCP");
  const auto at=packet.find("Voice-Message: 2/0");
  packet.replace(at,strlen("Voice-Message: 2/0"),"Voice-Message: "+std::to_string(messages)+"/0");
  return packet;
 };
 clock_ms+=10;notifier.send_to(phone,notify(1,2));one(notifier,"SIP/2.0 200");
 assert(phone.inbound_tcp_flow_.socket==notifier.esp&&"valid NOTIFY closed the spare at EAGAIN");
 const uint32_t first_deadline=phone.inbound_tcp_flow_.ingress_deadline;
 char byte;assert(recv(notifier.esp,&byte,1,MSG_PEEK|MSG_DONTWAIT)<0&&
                  (errno==EAGAIN||errno==EWOULDBLOCK));
 clock_ms+=1000;notifier.send_to(phone,notify(2,3));one(notifier,"SIP/2.0 200");
 assert(phone.mwi_.state(0).available&&phone.mwi_.state(0).new_messages==3);
 assert(phone.inbound_tcp_flow_.socket==notifier.esp);
 const uint32_t second_deadline=phone.inbound_tcp_flow_.ingress_deadline;
 assert(second_deadline==clock_ms+SIP_TRANSACTION_TIMEOUT_MS&&second_deadline>first_deadline);
 assert(!phone.registration_.account(0).config.tcp&&phone.registration_.is_registered("office"));
 assert(phone.sip_socket_==udp_socket&&phone.call_id_=="existing-udp-call"&&phone.media_active_);
 if(mode=="expiry"){
  clock_ms=first_deadline;
  phone.handle_tcp_peer_loss_(&phone.inbound_tcp_flow_,first_deadline);
  assert(phone.inbound_tcp_flow_.socket==notifier.esp&&"old deadline closed a renewed spare");
  clock_ms=second_deadline;
  phone.handle_tcp_peer_loss_(&phone.inbound_tcp_flow_,second_deadline);
  assert(phone.inbound_tcp_flow_.socket<0);
 }else if(mode=="eof"){
  assert(shutdown(notifier.fd,SHUT_WR)==0);
  phone.handle_sip_stream_(notifier.esp,notifier.address);
  assert(phone.inbound_tcp_flow_.socket<0);
 }else if(mode=="shutdown"){
  phone.close_tcp_flow_(phone.inbound_tcp_flow_);
  assert(phone.inbound_tcp_flow_.socket<0&&phone.inbound_tcp_flow_.rx_buffer.empty());
 }else if(mode=="new-invite"){
  phone.call_id_.clear();phone.media_active_=false;phone.active_account_=-1;
  Peer primary(true);phone.accept_tcp_client_(primary.esp,primary.address);
  assert(phone.tcp_flow_.socket==primary.esp);
  Peer caller(true);phone.accept_tcp_client_(caller.esp,caller.address);
  assert(phone.inbound_tcp_flow_.socket==caller.esp&&phone.tcp_flow_.socket==primary.esp);
  assert(fcntl(notifier.esp,F_GETFD)<0&&errno==EBADF);
  auto invite=request(caller,"INVITE",1,"","new-call","","caller");
  invite.replace(invite.find("sip:esp@127.0.0.1"),strlen("sip:esp@127.0.0.1"),"sip:esphome-office@127.0.0.1");
  invite.replace(invite.find("To: <sip:esp@127.0.0.1>;tag=\r\n"),strlen("To: <sip:esp@127.0.0.1>;tag=\r\n"),"To: <sip:esp@127.0.0.1>\r\n");
  invite.replace(invite.find("Content-Length: 0"),strlen("Content-Length: 0"),"Content-Length: 3");invite+="v=0";
  caller.send_to(phone,invite);one(caller,"SIP/2.0 100");
  assert(phone.call_id_=="new-call"&&phone.dialog_account_socket_==caller.esp);
  auto*adopted=phone.tcp_flow_for_socket_(caller.esp);
  assert(adopted!=nullptr&&adopted->ingress_deadline==0&&"spare lease leaked into an adopted INVITE");
  assert(fcntl(primary.esp,F_GETFD)>=0&&"new INVITE evicted unread primary bytes");
 }else if(mode=="pending-rx"||mode=="pending-tx"){
  const auto third=notify(3,4);
  if(mode=="pending-rx")notifier.send_to(phone,third.substr(0,40));
  else{blocked_fd=notifier.esp;notifier.send_to(phone,third);assert(!phone.inbound_tcp_flow_.tx_pending.empty());}
  Peer other(true);phone.accept_tcp_client_(other.esp,other.address);
  assert(fcntl(other.esp,F_GETFD)<0&&errno==EBADF);
  assert(phone.inbound_tcp_flow_.socket==notifier.esp&&phone.tcp_flow_.socket<0);
  if(mode=="pending-rx")notifier.send_to(phone,third.substr(40));
  else{blocked_fd=-1;clock_ms+=100;assert(phone.pump_tcp_tx_(phone.inbound_tcp_flow_,true));}
  one(notifier,"SIP/2.0 200");
  assert(phone.inbound_tcp_flow_.socket==notifier.esp&&phone.mwi_.state(0).new_messages==4);
 }else assert(mode=="reuse");
 if(mode!="new-invite")assert(phone.call_id_=="existing-udp-call"&&phone.media_active_);
 assert(phone.sip_socket_==udp_socket&&phone.registration_.is_registered("office"));
 blocked_fd=-1;phone.close_tcp_flow_(phone.inbound_tcp_flow_);phone.close_tcp_flow_(phone.tcp_flow_);
 for(auto&flow:phone.registration_flows_)phone.close_tcp_flow_(flow);close(phone.sip_socket_);
}
'''
    cpp = folder / "notify.cpp"
    cpp.write_text(code)
    binary = folder / "notify"
    built = subprocess.run([
        "g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-misleading-indentation", "-g",
        "-fsanitize=address,undefined", "-fno-pie", "-no-pie", "-DUSE_ESPHOME_VOIP_REGISTRATION",
        "-DUSE_ESPHOME_VOIP_MWI", "-I", str(folder), "-I", str(SOURCE),
        "-I", str(SOURCE.parents[2]), str(cpp), str(SOURCE / "sip_mwi.cpp"),
        str(SOURCE / "sip_registration.cpp"), "-lcrypto", "-Wl,--wrap=send", "-o", str(binary),
    ], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    return binary


@pytest.mark.parametrize("mode", ["reuse", "expiry", "eof", "shutdown", "new-invite", "pending-rx", "pending-tx"])
def test_notify_spare_lifetime_and_bounded_admission(notify_lifetime_binary, mode):
    result = subprocess.run([notify_lifetime_binary, mode], capture_output=True, text=True, timeout=8)
    assert result.returncode == 0, result.stdout + result.stderr
