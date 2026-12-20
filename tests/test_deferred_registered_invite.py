"""Public line selection through real deferred FSM and registered wire client."""
import subprocess

import pytest

from test_correlated_call_behavior import correlated_fixture_source, write_consumer_includes
from test_refer_dialog_runtime import ROOT, SOURCE, block
from test_sip_registration_transport import registration_transport_source


def app_source(managed=False):
    # Reuse the existing application boundary fixture, retaining its real Phonebook.
    original = correlated_fixture_source()
    app = block(original, 'class VoipStack {') + ';'
    app = app.replace('Transport transport, *transport_=&transport;',
                      'std::unique_ptr<AppTransport> transport_=std::make_unique<AppTransport>();')
    app = app.replace('  unsigned terminations=0;', '''  unsigned terminations=0;
  std::string pending_line_,default_line_="ha";bool force_direct_call_=false;
  std::atomic<bool>audio_devices_active_{false};std::atomic<uint32_t>rx_playout_state_{0};void*rx_task_handle_=nullptr;
  bool is_active()const{return call_state_!=CallState::IDLE&&!call_state_is_terminating(call_state_);}
  void finish_call_termination_(){call_state_=CallState::IDLE;identity={};}
  void set_terminal_response_(const std::string&,const std::string&){}
  bool send_sip_cancel_(const std::string&id){return transport_->send_cancel_unlocked_(id);}
  bool send_sip_bye_(const std::string&id){return transport_->send_bye_unlocked_(id);}
  void send_sip_final_response_(const std::string&,const std::string&){}
  void end_call_(CallEndReason why,const std::string&){++terminations;termination_reason=why;terminated_identity=identity;call_state_=CallState::IDLE;identity={};}
  bool is_registered(const std::string&id){return transport_->is_registered(id);}
  bool select_line(const std::string&);
  void set_outgoing_line_(const std::string&);
  void publish_account_changed_(const std::string&){}
  bool resolve_selected_dial_target_(){return false;}
  void start_call_on_line_(const std::string&,const std::string&);
''')
    for marker, replacement in [
        ('void request_call_termination_(', 'void request_call_termination_(const TerminationIntent&);'),
        ('void stop()', 'void stop();'),
        ('bool send_sip_invite_(', '''bool send_sip_invite_(const std::string&id,const std::string&cr,const std::string&cn,const std::string&dr,const std::string&dn){
          ++invites;return transport_->send_invite_unlocked_(id,cr,cn,dr,dn);}'''),
        ('void set_remote_sip_transport_tcp(', 'void set_remote_sip_transport_tcp(bool value){transport_->remote_sip_tcp_=value;}'),
        ('void set_remote_endpoint(', '''void set_remote_endpoint(const std::string&host,uint16_t port,uint16_t){
          in_addr addr{};assert(inet_aton(host.c_str(),&addr));transport_->remote_ip_v4_=ntohl(addr.s_addr);transport_->remote_sip_port_=port;}'''),
    ]:
        app = app.replace(block(app, marker), replacement)
    # The source's methods remain unchanged, including public line cleanup.
    fsm = (SOURCE / 'voip_fsm.cpp').read_text()
    settings = (SOURCE / 'voip_settings.cpp').read_text()
    registration = (SOURCE / 'voip_registration.cpp').read_text()
    methods = fsm[fsm.index('bool VoipStack::can_start_call_()'):fsm.index('void VoipStack::stop()')]
    methods += settings[settings.index('void VoipStack::call(const std::string &value)'):settings.index('void VoipStack::next_contact()')]
    start=settings.index('#ifdef USE_ESPHOME_VOIP_DIRECTORY\nstd::string VoipStack::get_current_destination()')
    methods += settings[start:settings.index('void VoipStack::publish_destination_()',start)]
    for marker in ['void VoipStack::begin_application_media_start_(', 'void VoipStack::pump_application_media_start_(',
                   'void VoipStack::finish_application_media_start_(', 'void VoipStack::request_call_termination_(',
                   'void VoipStack::stop()']:
        methods += '\n' + block(fsm,marker)
    for marker in ['bool VoipStack::select_line(',
                   'void VoipStack::set_outgoing_line_(',
                   'void VoipStack::start_call_on_line_(']:
        methods += '\n' + block(registration,marker)
    if managed:
        header = (SOURCE / 'voip_stack.h').read_text()
        app = app.replace('bool resolve_selected_dial_target_(){return false;}', '''
  bool resolve_selected_dial_target_();
  std::string ha_display_name_="Primary user";
  struct Provider { const void *owner=nullptr; std::string account_id; };
  std::array<Provider,4> directory_providers_{};
  bool use_managed_directory_line_(const ContactEntry&,std::string_view)const;
  std::string_view get_contact_account_view(const ContactEntry&)const;
  bool call_contact(const std::string&,std::string_view);
''' + block(header, 'const std::string &get_caller_display_name()'))
        for marker in ['bool VoipStack::use_managed_directory_line_(',
                       'bool VoipStack::resolve_selected_dial_target_(',
                       'std::string_view VoipStack::get_contact_account_view(',
                       'bool VoipStack::call_contact(']:
            methods += '\n' + block(settings, marker)
    _parser=(SOURCE/'sip_message.cpp').read_text()
    # URI helpers are defined in the existing wire fixture where available.
    return app + '\n' + methods


def build(folder, managed=False):
    write_consumer_includes(folder)
    (folder/'esphome/core/defines.h').write_text('')
    code=registration_transport_source(full_invite=True)
    if managed:
        code += '\n' + block((SOURCE / 'sip_registration_transport.cpp').read_text(),
                            'bool SipTransport::queue_managed_account_(')
    code=code.replace('std::string make_token(const char *prefix){return std::string(prefix)+"new";}',
                      'std::string make_token(const char *prefix){static unsigned token=0;return std::string(prefix)+std::to_string(++token);}')
    fixture=(ROOT/'tests/fixtures/registration_transport.cpp').read_text()
    peers=(ROOT/'tests/fixtures/refer_wire_main.cpp').read_text().split('std::string begin(')[0]
    helpers=fixture.split('int main(')[0].replace('"office"','"qa"')
    helpers=helpers.replace('hooks.random = esp_random;',
                            'hooks.random = +[]()->uint32_t{static uint32_t token=100;return ++token;};')
    code += '\n'+peers+'\n'+helpers
    parser=(SOURCE/'sip_message.cpp').read_text()
    for marker in ['std::string sip_prefix_target_user(', 'std::string sip_normalize_dial_target(']:
        if marker not in code:
            code += '\n'+block(parser,marker)
    code += r'''
// Only the ESP application speaker boundary is deterministic. Socket I/O,
// REGISTER, digest challenge processing and INVITE/BYE/CANCEL are production.
#define USE_ESP32
#define USE_ESPHOME_VOIP_STACK_SPEAKER
#include "phonebook.h"
#include "voip_fsm.h"
#include <iostream>
#include <functional>
#define ESP_LOGE(...) ((void)0)
using namespace esphome::voip_stack;
void xTaskNotifyGive(void*){}
struct SipTransportSnapshot {uint32_t remote_ip_v4;uint16_t remote_sip_port;bool sip_tcp;bool terminal_transaction_pending;};
struct AppTransport: SipTransport {
 bool originate(const std::string&host,uint16_t port){in_addr addr{};assert(inet_aton(host.c_str(),&addr));remote_ip_v4_=ntohl(addr.s_addr);remote_sip_port_=port;return true;}
 void set_sip_signaling_transport(bool value){remote_sip_tcp_=value;}
 SipTransportSnapshot snapshot()const{return {remote_ip_v4_.load(),remote_sip_port_.load(),remote_sip_tcp_.load(),false};}
 bool is_connected()const{return !call_id_.empty();}
 void disconnect(){reset_dialog_();}
 bool prepare_media_path(){return true;}bool commit_media_path(){return true;}void abort_media_path(){}
};
struct Trigger{unsigned calls=0;template<class...T>void trigger(T...){++calls;}};
'''+app_source(managed)+r'''
void bind_line(SipTransport&s,Peer&peer,size_t slot,const std::string&id,const std::string&user){
 if(peer.tcp)s.registration_flows_[slot].socket=peer.esp;
 SipAccountConfig c;c.id=id;c.registrar="127.0.0.1";c.domain="pbx.example";
 c.username=user;c.password="test-only-password";c.tcp=peer.tcp;c.port=ntohs(peer.address.sin_port);
 assert(s.registration_.set_account(c,clock_ms));s.registration_.tick(clock_ms);
 auto request=pick(peer.drain(),"REGISTER");auto answer=response(request,200);
 answer.insert(answer.find("Content-Length:"),"Contact: "+header_value(request,"Contact")+"\r\n");
 peer.send_to(s,answer);assert(s.registration_.is_registered(id));
}
int main(int argc,char**argv){
 assert(argc==4);const std::string scenario=argv[1];unsigned status=std::stoul(argv[2]);bool tcp=std::string(argv[3])=="tcp";
 VoipStack app;auto&s=*app.transport_;Peer qa(tcp),ha(tcp);
 bind_account(s,qa,"7101"); // actual REGISTER qa/7101 initializes the existing hooks/owner.
 bind_line(s,ha,1,"ha","home-user");
#ifdef USE_VOIP_HA_AUTO_REGISTER
 if(scenario.rfind("managed-",0)==0){
  const bool foreign=scenario=="managed-foreign",manual=scenario=="managed-manual";
  const bool explicit_line=scenario=="managed-explicit";
  bind_line(s,foreign?qa:ha,2,"ha:2","Second line");
  const auto contact=s.registration_.account(2).contact;
  assert(contact.find("sip:esphome-ha%3A2@")==0);
  const auto incoming_user=sip_user_from_header(contact);
  assert(incoming_user=="esphome-ha:2"&&s.registration_.match_incoming(incoming_user,INADDR_LOOPBACK,false,-1)==2);
  app.phonebook_.clear();
  int provider;
  ContactEntry entry;entry.name="Welcome";entry.id="welcome";entry.route="sip:102@pbx.example";
  entry.account_id=manual?"qa":"ha";
  assert(app.phonebook_.replace_directory(&provider,&entry,1)==DirectoryCommitResult::APPLIED);
  app.selected_dial_target_="welcome";
  assert(app.select_line("ha:2"));
  if(!manual&&!foreign)assert(app.selected_dial_target_resolved_&&app.get_current_destination()=="Welcome");
  if(explicit_line)app.start_call_on_line("102","ha",false,false);
  else assert(app.call_contact("welcome",manual?"qa":"ha"));
  assert(!app.call_contact("welcome","ha"));
  const int expected=manual?0:(foreign||explicit_line?1:2);
  assert(s.active_account_==expected&&app.default_line_=="ha:2");
  assert(app.select_line("ha")&&s.active_account_==expected);
  auto &peer=manual?qa:ha;
  const auto invite=pick(peer.drain(),"INVITE");
  assert(invite.rfind("INVITE sip:102@pbx.example ",0)==0);
  const auto from=header_value(invite,"From");
  if(expected==2){
   assert(from.find("\"Second line\" <sip:Second%20line@pbx.example>")!=std::string::npos);
   assert(header_value(invite,"Contact").find("esphome-ha%3A2@")!=std::string::npos);
   assert(app.identity.caller_name=="Second line"&&app.identity.caller_route=="Second line");
  }else if(expected==1)assert(from.find("\"Primary user\" <sip:home-user@pbx.example>")!=std::string::npos);
  else assert(from.find("7101@pbx.example")!=std::string::npos);
  peer.send_to(s,response(invite,200));assert(!pick(peer.drain(),"ACK").empty());
  assert(s.send_bye_unlocked_(s.call_id_));const auto bye=pick(peer.drain(),"BYE");
  peer.send_to(s,response(bye,200));assert(s.call_id_.empty()&&s.active_account_==-1);
  assert(s.registration_.is_registered("ha")&&s.registration_.is_registered("ha:2"));
  for(auto&flow:s.registration_flows_)s.close_tcp_flow_(flow);close(s.sip_socket_);return 0;
 }
#endif
 if(scenario=="initial-user"||scenario=="initial-uri"||scenario=="public-uri"){
  app.phonebook_.clear();app.default_line_="qa";
  const std::string target=scenario=="initial-user"?"7102":"sip:7102@foreign.example:5080;transport=udp";
  if(scenario=="public-uri")app.call(target);else{app.selected_dial_target_=target;app.start();}
  const auto invite=pick(qa.drain(),"INVITE");
  const std::string uri=scenario=="initial-user"?"sip:7102@pbx.example":target;
  assert(invite.rfind("INVITE "+uri+" SIP/2.0",0)==0);
  assert(header_value(invite,"From").find("7101@pbx.example")!=std::string::npos);
  assert(s.active_account_==0&&ha.drain().empty()&&app.identity.dest_route==target);
  for(auto&flow:s.registration_flows_)s.close_tcp_flow_(flow);close(s.sip_socket_);return 0;
 }
 app.sink_ready=false;
 app.start_call_on_line("7102","qa",false,false);
 assert(app.call_state_==CallState::CALLING&&qa.drain().empty());
 assert(app.pending_media_start_==VoipStack::ApplicationMediaStart::ORIGINATE);
 if(scenario=="abort"||scenario=="timeout"){
  if(scenario=="abort")app.stop();else{clock_ms+=5001;app.pump_application_media_start_();}
  assert(app.call_state_==CallState::IDLE&&s.next_account_==-1);
  app.sink_ready=true;app.call("home-target");
  auto invite=pick(ha.drain(),"INVITE");assert(header_value(invite,"From").find("home-user@pbx.example")!=std::string::npos);
  assert(s.active_account_==1&&qa.drain().empty());
 }else{
  assert(app.select_line("ha"));
  app.start_call_on_line("not-admitted","ha",false,false);
  app.sink_ready=true;app.pump_application_media_start_();
  auto first=pick(qa.drain(),"INVITE");
  std::cout<<"initial_from="<<header_value(first,"From")<<std::endl;
  qa.send_to(s,response(first,status));auto records=qa.drain();
  assert(!pick(records,"ACK").empty());
  std::string retried;
  for(const auto&m:records)if(m.rfind("INVITE ",0)==0)retried=m;
  assert(!retried.empty()&&"REGISTER-active delayed line lost: INVITE challenge has ACK but no authenticated retry");
  assert(header_value(retried,"From").find("7101@pbx.example")!=std::string::npos);
  assert(header_value(retried,status==401?"Authorization":"Proxy-Authorization").find("username=\"7101\"")!=std::string::npos);
  assert(header_value(retried,"Call-ID")==header_value(first,"Call-ID")&&cseq_number(header_value(retried,"CSeq"))>cseq_number(header_value(first,"CSeq")));
  assert(via_branch(header_value(retried,"Via"))!=via_branch(header_value(first,"Via")));
  assert(message_body(retried)==message_body(first)&&s.active_account_==0&&ha.drain().empty());
  qa.send_to(s,response(retried,200));assert(!pick(qa.drain(),"ACK").empty());
  assert(s.send_bye_unlocked_(s.call_id_));auto bye=pick(qa.drain(),"BYE");qa.send_to(s,response(bye,200));
  assert(s.call_id_.empty()&&s.active_account_==-1&&s.registration_.is_registered("qa")&&s.registration_.is_registered("ha"));
  app.stop();app.call("home-target");auto home=pick(ha.drain(),"INVITE");
  assert(header_value(home,"From").find("home-user@pbx.example")!=std::string::npos);
  assert(s.active_account_==1&&header_value(home,"Authorization").empty()&&qa.drain().empty());
 }
 for(auto&flow:s.registration_flows_)s.close_tcp_flow_(flow);close(s.sip_socket_);
}
'''
    cpp=folder/'deferred.cpp'
    cpp.write_text(code)
    binary=folder/'deferred'
    flags = ['-DUSE_VOIP_HA_AUTO_REGISTER', '-DVOIP_REGISTRATION_CAPACITY=3', '-DUSE_ESPHOME_VOIP_DIRECTORY',
             '-DUSE_ESPHOME_VOIP_CONTACT_METADATA'] if managed else []
    built=subprocess.run(['g++','-std=c++17','-Wall','-Wextra','-g','-fsanitize=address,undefined','-fno-pie','-no-pie', *flags,
        '-DUSE_ESPHOME_VOIP_REGISTRATION','-I',str(folder),'-I',str(ROOT),'-I',str(SOURCE),str(cpp),
        str(SOURCE/'sip_registration.cpp'),'-lcrypto','-o',str(binary)],capture_output=True,text=True)
    (folder/'compile.stderr').write_text(built.stderr)
    assert built.returncode==0,built.stderr
    return binary


@pytest.fixture(scope='module')
def deferred_binary(tmp_path_factory):
    return build(tmp_path_factory.mktemp('deferred-account'))


@pytest.fixture(scope='module')
def managed_directory_binary(tmp_path_factory):
    return build(tmp_path_factory.mktemp('managed-directory'), managed=True)


@pytest.mark.parametrize("scenario", ["managed-directory", "managed-explicit", "managed-manual", "managed-foreign"])
def test_directory_uses_selected_managed_identity_on_same_pbx(managed_directory_binary, scenario):
    run = subprocess.run([managed_directory_binary, scenario, "200", "udp"], capture_output=True, text=True, timeout=10)
    assert run.returncode == 0, run.stdout + run.stderr


@pytest.mark.parametrize('transport',['udp','tcp'])
@pytest.mark.parametrize('status',[401,407])
def test_registered_deferred_invite_retries_on_its_original_account(deferred_binary,transport,status):
    run=subprocess.run([deferred_binary,'retry',str(status),transport],capture_output=True,text=True,timeout=10)
    assert run.returncode==0,run.stdout+run.stderr


@pytest.mark.parametrize('transport',['udp','tcp'])
@pytest.mark.parametrize('scenario',['abort','timeout'])
def test_preinvite_abort_releases_line_before_default_ha_call(deferred_binary,transport,scenario):
    run=subprocess.run([deferred_binary,scenario,'401',transport],capture_output=True,text=True,timeout=10)
    assert run.returncode==0,run.stdout+run.stderr


@pytest.mark.parametrize('transport', ['udp', 'tcp'])
@pytest.mark.parametrize('scenario', ['initial-user', 'initial-uri', 'public-uri'])
def test_initial_target_without_ldap_uses_registered_account_and_wire_uri(deferred_binary, transport, scenario):
    run = subprocess.run([deferred_binary, scenario, '401', transport], capture_output=True, text=True, timeout=10)
    assert run.returncode == 0, run.stdout + run.stderr
