"""Use the dialog's current SIP identity and account for caller photos."""
import subprocess

import pytest

from test_refer_dialog_runtime import ROOT, SOURCE, block
from test_sip_registration_transport import registration_transport_source


@pytest.fixture(scope="module")
def contact_peer_binary(tmp_path_factory):
    folder = tmp_path_factory.mktemp("contact-peer")
    core = folder / "esphome/core"
    core.mkdir(parents=True)
    (core / "defines.h").write_text("")
    code = registration_transport_source(full_invite=True)
    code = code.replace(" Mutex tcp_send_mutex_", " mutable Mutex tcp_send_mutex_")
    code = code.replace("struct SipTransport: SipPhoneTransport {", """struct SipTransport: SipPhoneTransport {
 bool get_dialog_peer(const std::string&,std::string&,std::string&) const;""")
    code = code.replace("bool handle_update_(const std::string&,const sockaddr_in&){assert(false);return false;}",
                        "bool handle_update_(const std::string&,const sockaddr_in&);")
    code += block((SOURCE / "sip_transport.cpp").read_text(), "bool SipTransport::get_dialog_peer(")
    code += block((SOURCE / "sip_dialog_dispatch.cpp").read_text(), "bool SipTransport::handle_update_(")
    peers = (ROOT / "tests/fixtures/refer_wire_main.cpp").read_text()
    accounts = (ROOT / "tests/fixtures/registration_transport.cpp").read_text()
    code += "\n" + peers.split("std::string begin(")[0] + accounts.split("void complete_direct_connect(")[0]
    code += r'''
#define USE_ESP32
#include "phonebook.h"
#include "voip_fsm.h"
// Supply the current application call and state. SIP dispatch, account
// binding, contact resolution and directory replacement use the real owners.
struct VoipStack {
 Phonebook phonebook_;
 std::unique_ptr<SipTransport> transport_=std::make_unique<SipTransport>();
 std::string id, default_line_="other";
 struct Provider {const void *owner=nullptr;std::string account_id;};
 std::array<Provider,4> directory_providers_{};
 CallState state=CallState::IDLE;
 CallState get_call_state()const{return state;}
 std::string get_current_call_id_()const{return id;}
 std::string_view get_contact_account_view(const ContactEntry&)const;
 const ContactEntry *get_active_peer_contact()const;
};
'''
    code += block((SOURCE / "voip_settings.cpp").read_text(), "std::string_view VoipStack::get_contact_account_view(")
    code += block((SOURCE / "voip_fsm.cpp").read_text(), "const ContactEntry *VoipStack::get_active_peer_contact(")
    code += r'''
int main(int argc,char **argv){
 assert(argc==3);
 const std::string scenario=argv[1];
 VoipStack app; auto &phone=*app.transport_; Peer pbx(std::string(argv[2])=="tcp"); bind_account(phone,pbx);
 ContactEntry desk; desk.id="desk"; desk.name="Alex"; desk.account_id="office";
 desk.route="sip:101@PBX.example:5060"; desk.photo_url="https://photos.example/desk.jpg";
 auto other=desk; other.account_id="other"; other.photo_url="https://photos.example/other.jpg";
 auto next=desk; next.id="next"; next.route="sip:102@pbx.example"; next.photo_url="https://photos.example/next.jpg";
 auto caller=desk; caller.id="external"; caller.route="sip:external@pbx.example"; caller.kind=ContactKind::CONTACT;
 caller.number="301"; caller.other_numbers="+3906123456\n000123"; caller.photo_url="https://photos.example/caller.jpg";
 auto &book=app.phonebook_;
 int provider;
 assert(book.replace_directory(&provider,{other,desk,next,caller})==DirectoryCommitResult::APPLIED);
 assert(book.select("desk","other")&&!app.get_active_peer_contact());
 auto check=[&](const ContactEntry &expected){
   auto *actual=app.get_active_peer_contact();
   assert(actual&&actual->photo_url==expected.photo_url&&actual->account_id=="office");
   assert(book.current()->account_id=="other");
 };
 if(scenario=="incoming"){
   // From retains the trunk number. The display name, routing Contact and
   // currently selected directory row all point elsewhere.
   auto invite=request(pbx,"INVITE",1,"Contact: <sip:102@pbx.example>\r\n","trunk");
   invite.replace(invite.find("From: "),invite.find("\r\nTo:")-invite.find("From: "),
                  "From: \"Alex\" <sip:%2B3906123456@provider.example>;tag=remote");
   invite.erase(invite.find(";tag=local"),10);
   audio_format_list_default(&phone.offer_tx_formats_);
   pbx.send_to(phone,invite);
   assert(pick(pbx.drain(),"SIP/2.0").rfind("SIP/2.0 100",0)==0);
   const auto &signal=phone.delivered.back();
   assert(signal.type==SipSignalType::INVITE&&signal.from_registered_account);
   app.state=CallState::RINGING; app.id="previous"; assert(!app.get_active_peer_contact());
   app.id=signal.call_id; check(caller);
   auto conflict=next; conflict.number="+3906123456"; conflict.photo_url.clear();
   assert(book.replace_directory(&provider,{other,desk,conflict,caller})==DirectoryCommitResult::APPLIED);
   assert(!app.get_active_peer_contact());
   caller.other_numbers="000123";
   assert(book.replace_directory(&provider,{other,desk,next,caller})==DirectoryCommitResult::APPLIED);
   assert(!app.get_active_peer_contact());
   auto cancel=invite; cancel.replace(0,6,"CANCEL"); cancel.replace(cancel.rfind("INVITE"),6,"CANCEL");
   pbx.send_to(phone,cancel); assert(pbx.drain().size()==2&&phone.delivered.back().type==SipSignalType::CANCEL);
 }else{
   confirm_account_call(phone,pbx);
   app.state=CallState::IN_CALL; app.id=phone.call_id_; check(desk);
   if(scenario=="transfer"){
     const auto invite=account_refer(phone,pbx,"sip:102@pbx.example"); check(desk);
     pbx.send_to(phone,response(invite,200)); const auto messages=pbx.drain();
     assert(phone.call_id_!=app.id&&phone.delivered.back().type==SipSignalType::CONNECTED_IDENTITY);
     assert(phone.delivered.back().call_id==app.id); check(next);
     pbx.send_to(phone,response(pick(messages,"BYE",app.id),200));
     pbx.send_to(phone,response(pick(messages,"NOTIFY",app.id),200));
     phone.pump_refer_(); assert(!phone.refer_dialog_); check(next);
   }else{
     auto update=request(pbx,"UPDATE",5,"",app.id,phone.local_tag_,phone.remote_tag_);
     update.replace(update.find("From: ")+6,pbx.uri().size()+2,"\"Alex\" <sip:102@pbx.example>");
     pbx.send_to(phone,update);
     assert(pick(pbx.drain(),"SIP/2.0").rfind("SIP/2.0 200",0)==0); check(next);
   }
   app.state=CallState::TERMINATING; assert(!app.get_active_peer_contact());
   assert(phone.send_bye_unlocked_(phone.call_id_)); pbx.send_to(phone,response(pick(pbx.drain(),"BYE"),200));
 }
 assert(phone.call_id_.empty()&&!app.get_active_peer_contact()&&phone.registration_.is_registered("office"));
 for(auto &flow:phone.registration_flows_)phone.close_tcp_flow_(flow);
 close(phone.sip_socket_);
}
'''
    source = folder / "contact_peer.cpp"
    source.write_text(code)
    binary = folder / "contact_peer"
    built = subprocess.run(["g++", "-std=c++17", "-g1", "-fsanitize=address,undefined", "-fno-pie", "-no-pie",
                            "-DUSE_ESPHOME_VOIP_REGISTRATION", "-DUSE_ESPHOME_VOIP_CONTACT_METADATA",
                            "-DUSE_ESPHOME_VOIP_DIRECTORY", "-DUSE_ESPHOME_VOIP_CONTACT_PHOTO",
                            "-I", str(folder), "-I", str(ROOT), "-I", str(SOURCE),
                            str(source), str(SOURCE / "sip_registration.cpp"), "-lcrypto", "-o", str(binary)],
                           capture_output=True, text=True, timeout=90)
    assert built.returncode == 0, built.stderr
    return binary


@pytest.mark.parametrize("transport", ["udp", "tcp"])
@pytest.mark.parametrize("scenario", ["incoming", "update", "transfer"])
def test_contact_tracks_the_current_dialog_without_changing_selection(contact_peer_binary, scenario, transport):
    result = subprocess.run([contact_peer_binary, scenario, transport], capture_output=True, text=True, timeout=8)
    assert result.returncode == 0, result.stdout + result.stderr
