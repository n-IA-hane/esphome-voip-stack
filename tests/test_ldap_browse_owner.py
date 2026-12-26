"""Run the production LDAP worker and display handoff against an independent LDAP peer."""

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import socket
import subprocess

import pytest

from test_ldap_directory_owner_wire import message, response

ROOT = Path(__file__).resolve().parents[1]


def build_browser(folder, psram):
    # Only the ESP scheduler, hardware and account owner are replaced.
    headers = {
        "esphome/core/defines.h": "",
        "esphome/core/helpers.h": """
#pragma once
#include <cstdlib>
namespace esphome { template<class T>struct RAMAllocator {
 using value_type=T; enum { ALLOC_EXTERNAL=1 }; unsigned flags;
 explicit RAMAllocator(unsigned value=0):flags(value){}
 T*allocate(size_t n){return static_cast<T*>(std::malloc(n*sizeof(T)));}
 void deallocate(T*p,size_t){std::free(p);}
}; }
""",
        "esphome/core/log.h": "#define ESP_LOGW(...) ((void)0)\n#define ESP_LOGCONFIG(...) ((void)0)",
        "esphome/core/hal.h": "#pragma once\ninline uint32_t now_ms=100; inline uint32_t millis(){return now_ms;}",
        "esp_heap_caps.h": "#define heap_caps_free(p) free(p)",
        "esphome/core/automation.h": """
namespace esphome {
template<typename... T>struct Trigger{int count{};void trigger(T...){++count;}};
template<typename... T>struct Action{virtual void play(const T&...)=0;};
template<class T>struct Parented{T *parent_;};
}
""",
        "esphome/components/phone_client/worker.h": """
#pragma once
#include "esphome/components/phone_client/net_stream.h"
#include <cstdlib>
#include <functional>
namespace esphome {
namespace setup_priority {constexpr float AFTER_CONNECTION=100;}
struct Component{
 virtual void setup(){} virtual void loop(){} virtual void dump_config(){} virtual float get_setup_priority() const{return 0;}
 void mark_failed(){} bool is_failed() const{return false;} void disable_loop(){}
 uint32_t refresh_delay=0;
 std::function<void()> browse_timer;
 template<class F> void set_timeout(const char* name,uint32_t delay,F fire){
  if(std::string_view(name)=="refresh")refresh_delay=delay;
  else if(std::string_view(name)=="browse")browse_timer=fire;
 }
 void status_set_warning(){} void status_clear_warning(){}
 void cancel_timeout(const char* name){
  if(std::string_view(name)=="refresh")refresh_delay=0;
  else if(std::string_view(name)=="browse")browse_timer={};
 }
};
namespace phone_client {
struct WorkerComponent:Component{
 std::atomic<uint32_t> generation_{1};TcpStream stream_;bool buffers_psram_{};
 void lock_(){} void unlock_(){} void wake_worker_(){} void notify_main_(){}
 void interrupt_worker_(){++generation_;stream_.interrupt();}
 void *allocate_(size_t n,bool){return calloc(1,n);}
 bool setup_worker_(const char*){return true;} virtual void worker_run_()=0;
};
}}
""",
        "esphome/components/voip_stack/voip_stack.h": """
#pragma once
#include "esphome/components/voip_stack/phonebook.h"
#include <functional>
namespace esphome::voip_stack {
struct Config {
 std::string username,password="fixture",registrar="127.0.0.1";uint16_t port=5060;bool tcp=false;
 std::string address_of_record()const{return "sip:"+username+"@127.0.0.1";}
};
struct SipAccountSnapshot{Config config;uint32_t revision=1;bool registered=true;};
enum class CallState {IDLE, CALLING, IN_CALL};
inline bool is_managed_account_id(std::string_view id){return id=="ha"||id=="ha:2";}
struct VoipStack {
 std::string line="ha",dialed,used;
 void set_directory_navigation(std::function<bool(int)>){}
 size_t get_contact_count()const{return book.size();}
 const ContactEntry *get_contact(size_t i)const{return book.at(i);}
 bool idle=true;unsigned commits=0;Phonebook book;
 std::function<void(const std::string&)> change;
 std::function<void(CallState)> state;
 template<class F>void add_on_account_changed_callback(F f){change=f;}
 template<class F>void add_on_state_callback(F f){state=f;}
 bool is_idle()const{return idle;} bool is_registered(const std::string& id)const{return id==line;}
 std::string managed_directory_line()const{return line=="direct"?"ha":line;}
 void start_call_on_line(const std::string& target,const std::string& from,bool,bool){dialed=target;used=from;}
 bool get_account_snapshot(const std::string& id,SipAccountSnapshot* out){
   if(id!=managed_directory_line())return false;
   out->config.username=id=="ha"?"alex":"sam";return true;
 }
 DirectoryCommitResult commit_contact_directory(const void* owner,ContactEntry* rows,size_t count,const std::string&,DirectoryCommitInfo* info){
   auto result=book.replace_directory(owner,rows,count,info);
   if(result==DirectoryCommitResult::APPLIED){++commits;book.sort_by_name();}
   return result;
 }
 DirectoryCommitResult commit_contact_directory(const void* owner,std::vector<ContactEntry> entries,const std::string& account){
   return commit_contact_directory(owner,entries.data(),entries.size(),account,nullptr);
 }
};
}
""",
    }
    for path, data in headers.items():
        target = folder / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(data + "\n")
    directory = ROOT / "esphome/components/ldap_directory"
    binary = folder / "browser"
    result = subprocess.run([
        "g++", "-std=c++17", "-g", "-O1", "-fsanitize=address,undefined", "-no-pie",
        "-DUSE_ESP32", "-DUSE_ESPHOME_VOIP_DIRECTORY", "-DUSE_ESPHOME_VOIP_CONTACT_METADATA",
        "-DUSE_ESPHOME_VOIP_REGISTRATION", "-DUSE_LDAP_DIRECTORY_MANAGED_LINES", "-DUSE_LDAP_DIRECTORY_BROWSE",
        "-DUSE_LDAP_DIRECTORY_QUICK_DIAL",
        *(["-DUSE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM"] if psram else []),
        "-I", str(folder), "-I", str(ROOT), str(ROOT / "tests/ldap_browse_owner.cpp"),
        str(directory / "ldap_directory.cpp"), str(directory / "directory_contact.cpp"),
        str(directory / "ldap_protocol.cpp"), str(ROOT / "esphome/components/phone_client/net_stream.cpp"),
        "-o", str(binary),
    ], capture_output=True, text=True, timeout=90)
    assert result.returncode == 0, result.stderr
    return binary


def answer_page(stream, uid, start, pages):
    from ldap3.protocol.rfc4511 import LDAPMessage
    from ldap3.protocol.rfc2696 import RealSearchControlValue
    from pyasn1.codec.ber.decoder import decode
    from pyasn1.codec.ber.encoder import encode

    packet = message(stream)
    assert str(packet["protocolOp"]["bindRequest"]["name"]) == f"uid={uid},ou=accounts,dc=test"
    stream.sendall(response(packet["messageID"], "bindResponse"))
    cookie = b""
    for page in range(pages):
        packet = message(stream)
        mid = packet["messageID"]
        assert int(packet["protocolOp"]["searchRequest"]["sizeLimit"]) == 0
        assert "voipQuickDialPosition" not in map(str, packet["protocolOp"]["searchRequest"]["attributes"])
        request, rest = decode(bytes(packet["controls"][0]["controlValue"]), asn1Spec=RealSearchControlValue())
        assert not rest and int(request["size"]) == 4 and bytes(request["cookie"]) == cookie
        done, _ = decode(response(mid, "searchResDone"), asn1Spec=LDAPMessage())
        control = done["controls"][0]
        control["controlType"] = "1.2.840.113556.1.4.319"
        cookie = b"next\x00" if page == 0 else b""
        request["cookie"] = cookie
        control["controlValue"] = encode(request)
        requested = set(map(str, packet["protocolOp"]["searchRequest"]["attributes"]))
        assert {"voipService", "voipSipAccount", "voipNumberLabel", "voipPreferredNumber"} <= requested
        rows = [response(mid, "searchResEntry", row=start + page * 4 + n) for n in range(4)]
        speaker, _ = decode(rows[3], asn1Spec=LDAPMessage())
        speaker_attrs = speaker["protocolOp"]["searchResEntry"]["attributes"]
        speaker_attrs[4]["vals"][0] = "service"
        speaker_attrs[5]["type"] = "voipservice"
        speaker_attrs[5]["vals"][0] = "media"
        rows[3] = encode(speaker)
        if uid == "alex":
            single, _ = decode(rows[0], asn1Spec=LDAPMessage())
            line = single["protocolOp"]["searchResEntry"]["attributes"]
            line[5]["type"] = "voipsipaccount"
            line[5]["vals"][0] = "Studio%20Desk 418"
            line[6]["type"] = "voipnumberlabel"
            line[6]["vals"][0] = "cell +39999"
            rows[0] = encode(single)
        record, _ = decode(rows[1], asn1Spec=LDAPMessage())
        attrs = record["protocolOp"]["searchResEntry"]["attributes"]
        attrs[2]["vals"][1] = "+39123"
        attrs[3]["vals"][0] = "sip:102@pbx.example.test"
        attrs[5]["type"] = "voipnumberlabel"
        attrs[5]["vals"][0] = "home 102"
        attrs[5]["vals"][1] = "cell +39123"
        attrs[6]["type"] = "voipsipaccount"
        attrs[6]["vals"][0] = "Daniele%20Casa 418"
        attrs[6]["vals"][1] = "Desk"
        if uid == "sam" or page:
            attrs[7]["type"] = "voippreferrednumber"
            # An extension that is not a visible labeled number has no priority.
            attrs[7]["vals"][0] = "+39123" if uid == "sam" else "418"
        rows[1] = encode(record)
        invalid, _ = decode(rows[2], asn1Spec=LDAPMessage())
        fields = invalid["protocolOp"]["searchResEntry"]["attributes"]
        fields[5] = attrs[5]
        fields[6]["type"] = "voipPreferredNumber"
        fields[6]["vals"][0] = "102"
        fields[6]["vals"][1] = "+39123"
        rows[2] = encode(invalid)
        block = b"".join(rows)
        stream.sendall(block + encode(done))


def answer_quick(stream, uid, positions, *, legacy=False):
    from ldap3 import SUBTREE, DEREF_NEVER
    from ldap3.operation.search import search_operation
    from ldap3.protocol.rfc4511 import LDAPMessage
    from pyasn1.codec.ber.decoder import decode
    from pyasn1.codec.ber.encoder import encode

    packet = message(stream)
    ou = "accounts" if legacy else "espbooks"
    assert str(packet["protocolOp"]["bindRequest"]["name"]) == f"uid={uid},ou={ou},dc=test"
    stream.sendall(response(packet["messageID"], "bindResponse", code=49 if positions is None else 0))
    if positions is None:
        return
    # ldap3's decoder cannot read the nested OR filter. Compare its independent encoder.
    mid = int(packet["messageID"]) + 1
    request = LDAPMessage()
    request["messageID"] = mid
    request["protocolOp"]["searchRequest"] = search_operation(
        "dc=test", "(|(telephoneNumber=*)(labeledURI=*))", SUBTREE, DEREF_NEVER,
        ["uid", "cn", "displayName", "telephoneNumber", "labeledURI", "ou", "voipService", "voipQuickDialPosition",
         *([] if legacy else ["voipSipAccount", "voipNumberLabel", "voipPreferredNumber"])],
        256, 3, False, False, True)
    expected = encode(request)
    with stream.makefile("rb") as reader:
        assert reader.read(len(expected)) == expected
    for row, position in enumerate(positions):
        record, _ = decode(response(mid, "searchResEntry", row=row), asn1Spec=LDAPMessage())
        attrs = record["protocolOp"]["searchResEntry"]["attributes"]
        if row == 1:
            attrs[0]["vals"][0] = "phone-001"
            attrs[4]["vals"][0] = "sip_account"
        else:
            number = "+39005" if row == 4 else f"+3900{row}"
            attrs[2]["vals"][0] = number
            attrs[3]["vals"][0] = f"sip:{number}@pbx.example.test"
        if position:
            attrs[5]["type"] = "voipquickdialposition"
            attrs[5]["vals"][0] = str(position)
        if row == 1 and not legacy:
            attrs[5]["type"] = "voipquickdialposition"
            attrs[5]["vals"][0] = str(position)
            attrs[6]["type"] = "voipsipaccount"
            attrs[6]["vals"][0] = "phone-001 102"
            attrs[6]["vals"][1] = uid
            attrs[7]["type"] = "voipnumberlabel"
            attrs[7]["vals"][0] = "cell +39123"
            attrs[7]["vals"][1] = "work +39456"
            attrs[7]["vals"][2] = "other +39123"
            if uid == "sam":
                attrs[8]["type"] = "voippreferrednumber"
                attrs[8]["vals"][0] = "+39456"
        if row == 5:
            attrs[6]["type"] = "voipsipaccount"
            attrs[6]["vals"][0] = "Daniele%20Casa 418"
            attrs[6]["vals"][1] = "Desk"
            attrs[7]["type"] = "voipnumberlabel"
            attrs[7]["vals"][0] = "work +39005"
        if row == 3:
            attrs[4]["vals"][0] = "service"
            attrs[6]["type"] = "voipservice"
            attrs[6]["vals"][0] = "media"
        stream.sendall(encode(record))
    stream.sendall(response(mid, "searchResDone"))


@pytest.mark.parametrize("psram", [False, True])
def test_scrolling_keeps_quick_contacts_and_rejects_stale_pages(tmp_path, psram):
    binary = build_browser(tmp_path, psram)
    with socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as executor:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(4)

        def peer():
            for uid, start, pages in (("alex", [0, 2, 65, 64, 3, 1], 0), ("alex", [0, 1, 65, 64, 3, 2], 0),
                                      ("alex", 0, 2), ("alex", 0, 1), ("sam", None, 0), ("sam", [2, 1], 0),
                                      ("sam", 10, 1), ("sam", 10, 1), ("sam", 10, 1), ("sam", 10, 1), ("alex", [0, 0], 0),
                                      ("alex", [2, 1], -1)):
                stream, _ = listener.accept()
                with stream:
                    stream.settimeout(4)
                    if pages > 0:
                        answer_page(stream, uid, start, pages)
                    else:
                        answer_quick(stream, uid, start, legacy=pages < 0)
                    while stream.recv(256):
                        pass

        task = executor.submit(peer)
        result = subprocess.run([str(binary), str(listener.getsockname()[1])],
                                text=True, capture_output=True, timeout=15)
        task.result(timeout=6)
        assert result.returncode == 0, result.stderr
