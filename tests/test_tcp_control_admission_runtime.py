"""TCP storage admission stays separate from INVITE method admission."""

from production_sip_source import read_production_source

from pathlib import Path
import subprocess

import pytest

from test_refer_dialog_runtime import SOURCE, block
from test_sip_registration_transport import registration_transport_source


@pytest.fixture(scope="module")
def control_admission_binary(tmp_path_factory):
    folder = tmp_path_factory.mktemp("tcp-control-admission")
    defines = folder / "esphome/core/defines.h"
    defines.parent.mkdir(parents=True)
    defines.write_text("")
    code = registration_transport_source(full_invite=True)
    gate = "bool should_accept_session_()const{return true;}"
    assert gate in code
    code = code.replace(gate, "bool app_accept=true;bool should_accept_session_()const{return app_accept;}")
    code += "\n" + block(read_production_source(SOURCE / "sip_transport.cpp"), "void SipTransport::accept_tcp_client_(")
    peers = (Path(__file__).parent / "fixtures/refer_wire_main.cpp").read_text()
    code += "\n" + peers[:peers.index("std::string begin(")]
    account = (Path(__file__).parent / "fixtures/registration_transport.cpp").read_text()
    code += "\n" + account[:account.index("std::string account_refer(")]
    code += r'''
int blocked_fd=-1;size_t send_budget=0;
extern "C" ssize_t __real_send(int,const void*,size_t,int);
extern "C" ssize_t __wrap_send(int fd,const void*data,size_t size,int flags){
 if(fd==blocked_fd){
  if(send_budget==0){errno=EAGAIN;return -1;}
  const auto count=__real_send(fd,data,std::min(size,send_budget),flags);
  if(count>0)send_budget-=size_t(count);return count;
 }
 return __real_send(fd,data,size,flags);
}
void expect_status(Peer &peer,unsigned status){
 const auto replies=peer.drain();assert(replies.size()==1);
 if(replies[0].rfind("SIP/2.0 "+std::to_string(status),0)!=0)
  fprintf(stderr,"expected status %u, received %s\n",status,replies[0].substr(0,replies[0].find("\r\n")).c_str());
 assert(replies[0].rfind("SIP/2.0 "+std::to_string(status),0)==0);
}
int main(int argc,char **argv){
 assert(argc==2);const std::string scenario=argv[1];SipTransport s;Peer pbx(true);bind_account(s,pbx);
 s.call_id_.clear();s.media_active_=false;
 if(scenario.rfind("spare-",0)==0){
  Peer original(true);setup(s,original);s.app_accept=false;
  const bool busy=scenario=="spare-busy-invite";
  if(busy){s.call_id_.clear();s.media_active_=false;}
  Peer control(true);s.accept_tcp_client_(control.esp,control.address);
  assert(s.inbound_tcp_flow_.socket==control.esp);
  blocked_fd=control.esp;send_budget=scenario=="spare-eagain"?0:3;
  control.send_to(s,request(control,busy?"INVITE":"OPTIONS",1,"","probe","","probe"));
  assert(s.inbound_tcp_flow_.socket==control.esp&&!s.inbound_tcp_flow_.tx_pending.empty());
  assert(!s.reclaim_idle_inbound_tcp_(s.inbound_tcp_flow_));
  if(scenario=="spare-reclaim"){
   Peer third(true);s.accept_tcp_client_(third.esp,third.address);
   assert(fcntl(third.esp,F_GETFD)<0&&errno==EBADF);
   assert(s.inbound_tcp_flow_.socket==control.esp&&s.tcp_flow_.socket==original.esp);
  }
  if(scenario=="spare-deadline"){
   s.inbound_tcp_flow_.tx_deadline=1;
   assert(!s.pump_tcp_tx_(s.inbound_tcp_flow_,false));
   s.handle_tcp_peer_loss_(&s.inbound_tcp_flow_);
  }else{
   blocked_fd=-1;assert(s.pump_tcp_tx_(s.inbound_tcp_flow_,true));
   expect_status(control,busy?503:486);
   assert(s.inbound_tcp_flow_.socket==control.esp&&s.inbound_tcp_flow_.tx_pending.empty());
   const auto deadline=s.inbound_tcp_flow_.ingress_deadline.load();
   assert(deadline==clock_ms+SIP_TRANSACTION_TIMEOUT_MS);
   clock_ms=deadline;s.handle_tcp_peer_loss_(&s.inbound_tcp_flow_,deadline);
  }
  assert(s.inbound_tcp_flow_.socket<0&&s.inbound_tcp_flow_.tx_pending.empty());
  assert(s.tcp_flow_.socket==original.esp&&fcntl(original.esp,F_GETFD)>=0);
  assert(busy?(s.call_id_.empty()&&!s.media_active_):(s.call_id_=="original"&&s.media_active_));
  assert(s.registration_flows_[0].socket==pbx.esp&&s.registration_.is_registered("office"));
  blocked_fd=-1;
 }else if(scenario=="direct-primary"){
  Peer original(true);setup(s,original);s.app_accept=false;
  Peer control(true);s.accept_tcp_client_(control.esp,control.address);
  assert(s.inbound_tcp_flow_.socket==control.esp&&s.tcp_flow_.socket==original.esp);
  control.send_to(s,request(control,"OPTIONS",1,"","probe","","probe"));expect_status(control,486);
  assert(s.call_id_=="original"&&s.media_active_&&s.tcp_flow_.socket==original.esp);
  assert(s.inbound_tcp_flow_.socket==control.esp);
  const auto deadline=s.inbound_tcp_flow_.ingress_deadline.load();
  clock_ms=deadline;s.handle_tcp_peer_loss_(&s.inbound_tcp_flow_,deadline);
  assert(s.inbound_tcp_flow_.socket<0&&fcntl(original.esp,F_GETFD)>=0);
 }else if(scenario=="partial-primary" || scenario=="unread-primary"){
  Peer first(true);s.accept_tcp_client_(first.esp,first.address);
  const auto options=request(first,"OPTIONS",1,"","probe","","probe");
  const auto prefix=options.substr(0,8);
  if(scenario=="partial-primary"){
   assert(send(first.fd,prefix.data(),prefix.size(),0)==ssize_t(prefix.size()));
   s.handle_sip_stream_(first.esp,first.address);assert(s.tcp_flow_.rx_buffer==prefix);
  }else assert(send(first.fd,options.data(),options.size(),0)==ssize_t(options.size()));
  s.app_accept=false;Peer second(true);s.accept_tcp_client_(second.esp,second.address);
  assert(s.tcp_flow_.socket==first.esp&&s.inbound_tcp_flow_.socket==second.esp);
  Peer third(true);s.accept_tcp_client_(third.esp,third.address);
  assert(fcntl(third.esp,F_GETFD)<0&&errno==EBADF);
  assert(s.tcp_flow_.socket==first.esp&&s.inbound_tcp_flow_.socket==second.esp);
  if(scenario=="partial-primary")assert(s.tcp_flow_.rx_buffer==prefix);
  else assert(!s.tcp_flow_.received_record);
  second.send_to(s,request(second,"OPTIONS",1,"","second","","probe"));expect_status(second,486);
  assert(s.tcp_flow_.socket==first.esp&&fcntl(first.esp,F_GETFD)>=0&&s.call_id_.empty());
 }else{
  s.app_accept=false;Peer incoming(true);s.accept_tcp_client_(incoming.esp,incoming.address);
  assert(s.tcp_flow_for_socket_(incoming.esp)!=nullptr&&"busy application rejected TCP before method admission");
  if(scenario=="busy-options"){
   incoming.send_to(s,request(incoming,"OPTIONS",1,"","probe","","probe"));expect_status(incoming,486);
  }else{
   assert(scenario=="busy-invite");
   auto invite=request(incoming,"INVITE",1,"","unowned","","caller");
   // The registrar delivers this request to the Contact advertised by the office account.
   invite.replace(invite.find("sip:esp@127.0.0.1"), strlen("sip:esp@127.0.0.1"), "sip:esphome-office@127.0.0.1");
   invite.replace(invite.find("To: <sip:esp@127.0.0.1>;tag=\r\n"),strlen("To: <sip:esp@127.0.0.1>;tag=\r\n"),"To: <sip:esp@127.0.0.1>\r\n");
   incoming.send_to(s,invite);expect_status(incoming,486);
  }
  assert(s.call_id_.empty()&&!s.media_active_&&s.active_account_==-1);
  assert(s.registration_flows_[0].socket==pbx.esp&&s.registration_.is_registered("office"));
 }
 s.close_tcp_flow_(s.tcp_flow_);s.close_tcp_flow_(s.inbound_tcp_flow_);
 for(auto &flow:s.registration_flows_)s.close_tcp_flow_(flow);close(s.sip_socket_);
}
'''
    cpp = folder / "control.cpp"
    cpp.write_text(code)
    binary = folder / "control"
    built = subprocess.run([
        "g++", "-std=c++17", "-Wall", "-Wextra", "-g", "-fsanitize=address,undefined",
        "-fno-omit-frame-pointer", "-fno-pie", "-no-pie", "-DUSE_ESPHOME_VOIP_REGISTRATION",
        "-I", str(folder), "-I", str(SOURCE.parents[2]), "-I", str(SOURCE), str(cpp),
        str(SOURCE / "sip_registration.cpp"), "-lcrypto", "-Wl,--wrap=send", "-o", str(binary),
    ], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    return binary


@pytest.mark.parametrize("scenario", [
    "busy-options", "busy-invite", "direct-primary", "partial-primary", "unread-primary",
    "spare-partial", "spare-eagain", "spare-reclaim", "spare-deadline", "spare-busy-invite",
])
def test_control_tcp_admission_preserves_method_owners(control_admission_binary, scenario):
    result = subprocess.run([control_admission_binary, scenario], capture_output=True, text=True, timeout=8)
    assert result.returncode == 0, result.stdout + result.stderr
