"""Run the production LDAP worker and display handoff against an independent LDAP peer."""

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import socket
import subprocess

from test_ldap_directory_owner_wire import message, response

ROOT = Path(__file__).resolve().parents[1]


def build_browser(folder):
    # Only the ESP scheduler, hardware and account owner are replaced.
    headers = {
        "esphome/core/defines.h": "",
        "esphome/core/log.h": "#define ESP_LOGW(...) ((void)0)\n#define ESP_LOGCONFIG(...) ((void)0)",
        "esphome/core/hal.h": "inline uint32_t millis(){return 100;}",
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
namespace esphome {
namespace setup_priority {constexpr float AFTER_CONNECTION=100;}
struct Component{
 virtual void setup(){} virtual void loop(){} virtual void dump_config(){} virtual float get_setup_priority() const{return 0;}
 void mark_failed(){} bool is_failed() const{return false;} void disable_loop(){}
 template<class F> void set_timeout(const char*,uint32_t,F){}
 void status_set_warning(){} void status_clear_warning(){} void cancel_timeout(const char*){}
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
enum class CallState {IDLE, IN_CALL};
inline bool is_managed_account_id(std::string_view id){return id=="ha"||id=="ha2";}
struct VoipStack {
 std::string line="ha",dialed,used;
 bool idle=true;unsigned commits=0;size_t saved=0;
 std::function<void(const std::string&)> change;
 std::function<void(CallState)> state;
 template<class F>void add_on_account_changed_callback(F f){change=f;}
 template<class F>void add_on_state_callback(F f){state=f;}
 bool is_idle()const{return idle;} bool is_registered(const std::string& id)const{return id==line;}
 std::string managed_directory_line()const{return line;}
 void start_call_on_line(const std::string& target,const std::string& from,bool,bool){dialed=target;used=from;}
 bool get_account_snapshot(const std::string& id,SipAccountSnapshot* out){
   if(id!=line)return false;
   out->config.username=id=="ha"?"alex":"sam";return true;
 }
 DirectoryCommitResult commit_contact_directory(const void*,ContactEntry*,size_t count,const std::string&,DirectoryCommitInfo*){
   ++commits;saved=count;return DirectoryCommitResult::APPLIED;
 }
 DirectoryCommitResult commit_contact_directory(const void*,std::vector<ContactEntry> entries,const std::string&){
   ++commits;saved=entries.size();return DirectoryCommitResult::APPLIED;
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
        request, rest = decode(bytes(packet["controls"][0]["controlValue"]), asn1Spec=RealSearchControlValue())
        assert not rest and int(request["size"]) == 4 and bytes(request["cookie"]) == cookie
        done, _ = decode(response(mid, "searchResDone"), asn1Spec=LDAPMessage())
        control = done["controls"][0]
        control["controlType"] = "1.2.840.113556.1.4.319"
        cookie = b"next\x00" if page == 0 else b""
        request["cookie"] = cookie
        control["controlValue"] = encode(request)
        block = b"".join(response(mid, "searchResEntry", row=start + page * 4 + n) for n in range(4))
        stream.sendall(block + encode(done))


def test_scrolling_keeps_quick_contacts_and_rejects_stale_pages(tmp_path):
    binary = build_browser(tmp_path)
    with socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as executor:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(4)

        def peer():
            for uid, start, pages in (("alex", 0, 2), ("alex", 0, 1), ("sam", 10, 1)):
                stream, _ = listener.accept()
                with stream:
                    stream.settimeout(4)
                    answer_page(stream, uid, start, pages)
                    while stream.recv(256):
                        pass

        task = executor.submit(peer)
        result = subprocess.run([str(binary), str(listener.getsockname()[1])],
                                text=True, capture_output=True, timeout=15)
        task.result(timeout=6)
        assert result.returncode == 0, result.stderr
