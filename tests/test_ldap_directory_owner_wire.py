"""Actual LDAP stage/commit owners over independent TCP and verified TLS peers."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os
import socket
import ssl
import subprocess

import pytest

from phone_client_openssl_adapter import write_adapter
from test_refer_dialog_runtime import block

ROOT = Path(os.environ.get("VOIP_TEST_PRODUCTION_ROOT", Path(__file__).resolve().parents[1]))


def build_owner(tmp_path_factory, extra=()):
    folder = tmp_path_factory.mktemp("ldap-owner-wire")
    adapter = write_adapter(folder)
    source = r'''
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "esphome/components/ldap_directory/directory_contact.h"
#include "esphome/components/voip_stack/phonebook.h"
#include "esphome/components/voip_stack/sip_uri_user.h"

#define ESP_LOGW(...) ((void)0)
namespace esphome::voip_stack {
constexpr size_t VOIP_STACK_MAX_ROUTE_ID_LEN=96;
URI_METHODS
class VoipStack {
 public:
 Phonebook phonebook_;
 struct DirectoryProvider {const void*owner=nullptr;std::string account_id;};
 std::array<DirectoryProvider,4> directory_providers_{};
 std::string device_route_id_="self";
 unsigned publications=0;
 void publish_phonebook_changed_(){++publications;}
 DirectoryCommitResult commit_contact_directory(const void*,std::vector<ContactEntry>,const std::string&);
 DirectoryCommitResult commit_contact_directory(const void*,ContactEntry*,size_t,const std::string&,DirectoryCommitInfo* = nullptr);
};
COMMIT_METHODS
}
namespace esphome::ldap_directory {
uint32_t millis(){return static_cast<uint32_t>(phone_client::monotonic_ms());}
struct Component {
 bool warning=false;unsigned timers=0;uint32_t timer_delay=0;
 template<class F>void set_timeout(const char*,uint32_t delay,F){++timers;timer_delay=delay;}
 void cancel_timeout(const char*){}
 void status_clear_warning(){warning=false;}
 void status_set_warning(){warning=true;}
};
struct Trigger {unsigned calls=0;void trigger(uint32_t){++calls;}};
// Platform/scheduling adapter only. Stage-owning production methods below are
// unchanged. The network and Phonebook collaborators are actual production.
class LdapDirectory:public Component {
 public:
 struct Configuration {
  std::string host="localhost",base_dn="ou=phonebook,dc=voip",bind_dn="uid={username},dc=voip",filter="(cn=*)",username="Caffè 20%@Casa,1",password="fixture-password",ca_pem,sip_host="pbx.example.test",sip_aor;
  uint16_t port=389,sip_port=5060;bool tls=false,sip_tcp=false,credentials_ready=true;
 }config_;
 std::mutex mutex_;
 std::atomic<uint32_t> generation_{1};
 uint32_t timeout_ms_=1000,refresh_ms_=300000,last_success_=0,result_generation_=0,result_code_=0;
 bool active_=true,enabled_=true,pending_result_=false,ready_=true,managed_by_ha_=false;
 uint8_t max_entries_=4;
 char receive_buffer_[8192]{};size_t receive_size_=sizeof receive_buffer_;
 voip_stack::ContactEntry stage_storage_[64],*stage_=stage_storage_;
 uint16_t result_discarded_=0,result_omitted_=0;
 bool result_limited_=false,search_limited_=false;
 size_t omitted_count_=0,discarded_count_=0;uint32_t reported_generation_=0;
 size_t stage_count_=0,stage_capacity_=4,contact_count_=0;
 const char*status_="updating";std::string account_id_="ha";
 voip_stack::VoipStack*parent_;phone_client::TcpStream stream_;
 Trigger updated_,error_,truncated_,invalid_records_;unsigned wakes=0;
 explicit LdapDirectory(voip_stack::VoipStack&p):parent_(&p){}
 void lock_(){mutex_.lock();}void unlock_(){mutex_.unlock();}
 void disable_loop(){}bool is_failed()const{return false;}
 void wake_worker_(){++wakes;}void notify_main_(){}
 void interrupt_worker_(){++generation_;stream_.interrupt();}
 void worker_run_();void loop();void reset_stage_();void stage_contact_(voip_stack::ContactEntry&&);void refresh();
};
OWNER_METHODS
}
int main(int argc,char**argv){
 assert(argc==5);using namespace esphome;
 const std::string mode=argv[1];voip_stack::VoipStack phone;ldap_directory::LdapDirectory directory(phone);
 directory.config_.port=std::stoi(argv[2]);directory.config_.tls=std::stoi(argv[3]);
 if(directory.config_.tls){std::ifstream file(argv[4]);directory.config_.ca_pem.assign(std::istreambuf_iterator<char>(file),{});}
 assert(phone.phonebook_.add_one("Manual|manual|192.0.2.9|5060|40000|sip_udp")==voip_stack::AddResult::Added);
 voip_stack::ContactEntry previous;previous.id="entry-old";previous.name="Old";previous.route="old";
 assert(phone.commit_contact_directory(&directory,&previous,1,"ha")==voip_stack::DirectoryCommitResult::APPLIED);
 const bool large=mode.rfind("large-",0)==0;
 if(large){directory.max_entries_=64;directory.stage_capacity_=64;}
 if(mode=="self-capacity")directory.config_.sip_aor="sip:phone-000@pbx.example.test";
 const auto initial_publications=phone.publications;
 directory.worker_run_();assert(directory.pending_result_);
 if(mode=="all-invalid-256"){
  assert(directory.result_discarded_==256&&directory.stage_count_==0);
  assert(directory.result_code_!=0&&"256 invalid rows must not wrap into empty success");
 }
 // Network completion must not expose a partial snapshot before the main loop.
 assert(phone.phonebook_.size()==2&&phone.phonebook_.find("Old")&&phone.publications==initial_publications);
 if(mode=="stale")++directory.generation_;
 directory.loop();
 if(large){
  const size_t rows=mode=="large-65"?65:256;
  assert(directory.updated_.calls==1&&directory.error_.calls==0&&std::string(directory.status_)=="truncated");
  assert(directory.warning&&directory.timer_delay==directory.refresh_ms_&&directory.truncated_.calls==1);
  assert(directory.contact_count_==63&&directory.omitted_count_==rows-63);
  assert(directory.search_limited_==(mode=="large-limited"));
  assert(phone.phonebook_.size()==64&&phone.phonebook_.find("Manual")&&!phone.phonebook_.find("Old"));
  for(size_t i=0;i<63;++i){char id[16];std::snprintf(id,sizeof(id),"row-%03u",static_cast<unsigned>(i));assert(phone.phonebook_.find_id(id));}
  assert(!phone.phonebook_.find_id("row-063")&&phone.publications==initial_publications+1);
 }else if(mode=="self-capacity"){
  assert(directory.updated_.calls==1&&directory.error_.calls==0&&std::string(directory.status_)=="ready");
  assert(directory.contact_count_==4&&directory.omitted_count_==0&&directory.discarded_count_==0);
  assert(phone.phonebook_.size()==5&&!phone.phonebook_.find_id("row-000"));
  for(unsigned i=1;i<=4;++i){char id[16];std::snprintf(id,sizeof(id),"row-%03u",i);assert(phone.phonebook_.find_id(id));}
 }else if(mode=="limit"){
  assert(directory.updated_.calls==1&&directory.error_.calls==0&&std::string(directory.status_)=="truncated");
  assert(directory.search_limited_&&directory.timer_delay==directory.refresh_ms_&&phone.phonebook_.find_id("entry-new"));
 }else if(mode=="success" || mode=="mixed"){
  assert(directory.warning==(mode=="mixed"));
  assert(directory.result_discarded_==(mode=="mixed"?1:0));
  assert(directory.updated_.calls==1&&directory.error_.calls==0&&std::string(directory.status_)=="ready");
  assert(phone.phonebook_.size()==2&&!phone.phonebook_.find("Old")&&phone.phonebook_.find("Manual"));
  const auto*contact=phone.phonebook_.find_id("entry-new");
  assert(contact&&contact->name=="New"&&contact->number=="102"&&contact->kind==voip_stack::ContactKind::CONTACT&&contact->auto_blf&&contact->account_id=="ha");
  assert(contact->route=="sip:Caff%C3%A8%2020%25%40Casa%2C1@pbx.example.test");
  assert(phone.publications==initial_publications+1);
 }else if(mode=="photo"){
  const auto*contact=phone.phonebook_.find_id("entry-new");
  assert(contact&&directory.updated_.calls==1&&phone.publications==initial_publications+1);
  assert(contact->route=="sip:Caff%C3%A8%2020%25%40Casa%2C1@pbx.example.test");
#ifdef USE_ESPHOME_VOIP_CONTACT_PHOTO
  assert(contact->photo_url=="http://192.0.2.10:8123/api/voip_stack/contact_photo/tok/a.jpg");
  assert(contact->categories=="Family\nKids"&&voip_stack::contact_has_category(*contact,"Kids"));
  assert(contact->number=="102"&&contact->other_numbers=="+3906123456\n000123");
  assert(phone.phonebook_.find_peer("sip:%2B3906123456@provider.example","ha",
      [](const voip_stack::ContactEntry &row){return std::string_view(row.account_id);})==contact);
#endif
 }else if(mode=="empty"){
  assert(directory.updated_.calls==1&&phone.phonebook_.size()==1&&phone.phonebook_.find("Manual"));
  assert(phone.publications==initial_publications+1);
 }else{
  assert(phone.phonebook_.size()==2&&phone.phonebook_.find("Old")&&phone.publications==initial_publications);
  assert(directory.updated_.calls==0);
  if(mode=="stale")assert(directory.error_.calls==0&&directory.timers==0);
  else assert(directory.error_.calls==1&&std::string(directory.status_)=="error");
  if(mode=="all-invalid-256")assert(directory.result_discarded_==256&&directory.warning);
 }
 assert(!directory.pending_result_&&directory.stage_count_==0);
 directory.stream_.close();directory.stream_.close();
 std::cout<<"PASS "<<mode<<" publications="<<phone.publications-initial_publications<<" invalid="<<directory.result_discarded_<<" sizeof_contact="<<sizeof(voip_stack::ContactEntry)<<"\n";
}
'''
    core = ROOT / "esphome/components/voip_stack"
    uri = (core / "sip_message.cpp").read_text()
    source = source.replace("URI_METHODS", "\n".join(block(uri, marker) for marker in [
        "std::string trim_copy(", "std::string sip_uri_user_decode(",
        "std::string sip_prefix_target_user(", "std::string sip_target_uri(",
    ]))
    settings = (core / "voip_settings.cpp").read_text()
    source = source.replace("COMMIT_METHODS", "\n".join(block(settings, marker) for marker in [
        "DirectoryCommitResult VoipStack::commit_contact_directory(const void *provider, std::vector",
        "DirectoryCommitResult VoipStack::commit_contact_directory(const void *provider, ContactEntry",
    ]))
    ldap = ROOT / "esphome/components/ldap_directory"
    owner = (ldap / "ldap_directory.cpp").read_text()
    source = source.replace("OWNER_METHODS", "\n".join(block(owner, marker) for marker in [
        "void LdapDirectory::worker_run_()", "void LdapDirectory::loop()",
        "void LdapDirectory::reset_stage_()", "void LdapDirectory::stage_contact_(", "void LdapDirectory::refresh()",
    ]))
    cpp = folder / "owner.cpp"
    cpp.write_text(source)
    binary = folder / "owner"
    built = subprocess.run(["g++", "-std=c++17", "-O1", "-g", "-pthread",
        "-fsanitize=address,undefined", "-fno-pie", "-no-pie", "-DUSE_ESP32",
        "-DUSE_ESPHOME_VOIP_DIRECTORY", "-DUSE_ESPHOME_VOIP_CONTACT_METADATA", "-DUSE_PHONE_CLIENT_TLS", *extra,
        "-I", str(folder), "-I", str(ROOT), str(cpp), str(adapter),
        str(ldap / "ldap_protocol.cpp"), str(ldap / "directory_contact.cpp"),
        str(ROOT / "esphome/components/phone_client/net_stream.cpp"),
        "-lssl", "-lcrypto", "-o", str(binary)], capture_output=True, text=True, timeout=90)
    assert built.returncode == 0, built.stderr
    return binary


@pytest.fixture(scope="module")
def owner_binary(tmp_path_factory):
    return build_owner(tmp_path_factory)


@pytest.fixture(scope="module")
def photo_owner_binary(tmp_path_factory):
    return build_owner(tmp_path_factory, ("-DUSE_ESPHOME_VOIP_CONTACT_PHOTO",))


@pytest.fixture(scope="module")
def tls_certificate(tmp_path_factory):
    folder = tmp_path_factory.mktemp("ldap-tls-certificate")
    certificate, key = folder / "certificate.pem", folder / "key.pem"
    result = subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
        "-keyout", str(key), "-out", str(certificate), "-days", "1", "-subj", "/CN=localhost",
        "-addext", "subjectAltName=DNS:localhost"], capture_output=True, text=True, timeout=15)
    assert result.returncode == 0, result.stderr
    return certificate, key


def message(stream):
    from ldap3.protocol.rfc4511 import LDAPMessage
    from pyasn1.codec.ber.decoder import decode
    packet = bytearray()
    while True:
        data = stream.recv(1)
        if not data:
            raise EOFError("LDAP request truncated")
        packet.extend(data)
        try:
            decoded, remaining = decode(bytes(packet), asn1Spec=LDAPMessage())
        except Exception:
            continue
        assert not remaining
        return decoded


PHOTO = "http://192.0.2.10:8123/api/voip_stack/contact_photo/tok/a.jpg"


def response(mid, operation, code=0, *, bad=False, row=None, media=False, extra_categories=False):
    from ldap3.protocol.rfc4511 import LDAPMessage
    from pyasn1.codec.ber.encoder import encode
    packet = LDAPMessage()
    packet["messageID"] = mid
    entry = packet["protocolOp"][operation]
    if operation == "searchResEntry":
        identifier = "entry-new" if row is None else f"row-{row:03d}"
        entry["object"] = f"uid={identifier},ou=phonebook,dc=voip"
        attributes = {"uid": identifier, "cn": "New" if row is None else f"Phone {row:03d}", "telephoneNumber": "102",
            "labeledURI": "sip:bad%00@pbx" if bad else "sip:Caff%C3%A8%2020%25%40Casa%2C1@pbx.example.test" if row is None else f"sip:phone-{row:03d}@pbx.example.test", "ou": "contact"}
        if media:
            # HA's managed directory: the photo link may precede the SIP route.
            attributes["labeledURI"] = [PHOTO + " photo", attributes["labeledURI"]]
            attributes["businessCategory"] = ["Family", "Kids"]
            attributes["telephoneNumber"] = ["102", "+3906123456", "000123"]
            if extra_categories:
                # Optional values must not break the rest of a valid directory.
                attributes["businessCategory"] += ["z" * 2049] + [f"{i}\ninvalid" for i in range(17)]
        for index, (name, value) in enumerate(attributes.items()):
            entry["attributes"][index]["type"] = name
            for position, item in enumerate(value if isinstance(value, list) else [value]):
                entry["attributes"][index]["vals"][position] = item
    else:
        entry["resultCode"], entry["matchedDN"], entry["diagnosticMessage"] = code, "", ""
    return encode(packet)


@pytest.mark.parametrize("tls", [False, True], ids=["tcp", "verified-tls"])
@pytest.mark.parametrize("scenario", ["success", "mixed", "all-invalid", "all-invalid-256", "duplicate", "capacity", "empty", "limit", "truncated", "wrong-id", "stale", "large-65", "large-256", "large-limited", "overflow-257", "empty-limit", "self-capacity"])
def test_real_peer_atomic_snapshot_failure_manual_and_generation(owner_binary, tls_certificate, tls, scenario):
    certificate, key = tls_certificate
    with socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as executor:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(5)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(certificate, key)

        def peer():
            stream, _ = listener.accept()
            with stream:
                stream.settimeout(3)
                if tls:
                    stream = context.wrap_socket(stream, server_side=True)
                with stream:
                    bind = message(stream)
                    assert bind["protocolOp"].getName() == "bindRequest"
                    assert bytes(bind["protocolOp"]["bindRequest"]["name"]).decode() == r"uid=Caffè 20%@Casa\,1,dc=voip"
                    assert str(bind["protocolOp"]["bindRequest"]["authentication"]["simple"]) == "fixture-password"
                    stream.sendall(response(int(bind["messageID"]), "bindResponse"))
                    search = message(stream)
                    assert search["protocolOp"].getName() == "searchRequest"
                    assert int(search["protocolOp"]["searchRequest"]["sizeLimit"]) == 256
                    mid = int(search["messageID"])
                    if scenario == "self-capacity":
                        for row in reversed(range(5)):
                            stream.sendall(response(mid, "searchResEntry", row=row))
                        stream.sendall(response(mid, "searchResDone"))
                        assert message(stream)["protocolOp"].getName() == "unbindRequest"
                        return
                    if scenario == "all-invalid-256":
                        for row in range(256):
                            stream.sendall(response(mid, "searchResEntry", row=row, bad=True))
                        stream.sendall(response(mid, "searchResDone"))
                        assert message(stream)["protocolOp"].getName() == "unbindRequest"
                        return
                    if scenario.startswith("large-") or scenario == "overflow-257":
                        count = 65 if scenario == "large-65" else 257 if scenario == "overflow-257" else 256
                        # Reverse wire order proves selection does not depend on
                        # arrival order and still preserves the manual contact.
                        for row in reversed(range(count)):
                            stream.sendall(response(mid, "searchResEntry", row=row))
                        if scenario != "overflow-257":
                            stream.sendall(response(mid, "searchResDone", 4 if scenario == "large-limited" else 0))
                            assert message(stream)["protocolOp"].getName() == "unbindRequest"
                        return
                    if scenario in {"mixed", "all-invalid"}:
                        stream.sendall(response(mid, "searchResEntry", bad=True))
                    if scenario in {"duplicate", "capacity"}:
                        for _ in range(1 if scenario == "duplicate" else 4):
                            stream.sendall(response(mid, "searchResEntry"))
                    if scenario not in {"empty", "all-invalid", "empty-limit"}:
                        stream.sendall(response(mid + (scenario == "wrong-id"), "searchResEntry"))
                    if scenario != "truncated":
                        stream.sendall(response(mid, "searchResDone", 4 if scenario in {"limit", "empty-limit"} else 0))
                    if scenario in {"success", "mixed", "all-invalid", "duplicate", "empty", "stale", "limit"}:
                        assert message(stream)["protocolOp"].getName() == "unbindRequest"

        pending = executor.submit(peer)
        mode = scenario if scenario in {"success", "mixed", "empty", "stale", "limit", "all-invalid-256", "self-capacity"} or scenario.startswith("large-") else "failure"
        result = subprocess.run([owner_binary, mode, str(listener.getsockname()[1]), str(int(tls)), certificate],
                                capture_output=True, text=True, timeout=6)
        pending.result(timeout=5)
        assert result.returncode == 0, result.stdout + result.stderr
        assert result.stdout.startswith("PASS " + mode)
        if scenario == "all-invalid-256":
            assert "publications=0 invalid=256 " in result.stdout


@pytest.mark.parametrize("enabled", [False, True], ids=["default", "contact-photos"])
def test_contact_photos_request_categories_and_keep_media_only_when_enabled(owner_binary, photo_owner_binary, enabled):
    with socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as executor:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(5)

        def peer():
            stream, _ = listener.accept()
            with stream:
                stream.settimeout(3)
                bind = message(stream)
                stream.sendall(response(int(bind["messageID"]), "bindResponse"))
                search = message(stream)
                requested = [str(name) for name in search["protocolOp"]["searchRequest"]["attributes"]]
                mid = int(search["messageID"])
                stream.sendall(response(mid, "searchResEntry", media=True, extra_categories=enabled))
                stream.sendall(response(mid, "searchResDone"))
                assert message(stream)["protocolOp"].getName() == "unbindRequest"
                return requested

        pending = executor.submit(peer)
        binary = photo_owner_binary if enabled else owner_binary
        result = subprocess.run([binary, "photo", str(listener.getsockname()[1]), "0", "unused"],
                                capture_output=True, text=True, timeout=6)
        requested = pending.result(timeout=5)
    assert result.returncode == 0, result.stdout + result.stderr
    assert requested[:6] == ["uid", "cn", "displayName", "telephoneNumber", "labeledURI", "ou"]
    assert requested[6:] == (["businessCategory"] if enabled else [])
    symbols = subprocess.check_output(["nm", "-C", binary], text=True)
    assert ("esphome::ldap_directory::map_contact_media(" in symbols) is enabled
