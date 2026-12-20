"""Run production overlay/reset methods with an independent key-scoped NVS model."""
import subprocess

import pytest

from test_refer_dialog_runtime import SOURCE, block


def storage_source():
    header = (SOURCE / "voip_stack.h").read_text()
    source = (SOURCE / "voip_registration.cpp").read_text()
    saved_account = block(header, "struct SavedRegistrationAccount") + ";"
    saved = block(header, "struct SavedRegistration {") + ";"
    deleter = block(header, "struct RegistrationSavedDeleter") + ";"
    methods = "\n".join(block(source, name) for name in [
        "VoipStack::RegistrationSavedPtr VoipStack::allocate_registration_saved_(",
        "void VoipStack::initialize_registration_(",
        "void VoipStack::registration_state_callback_(",
        "void VoipStack::add_registration_account(",
        "void VoipStack::reconcile_outgoing_line_(", "bool VoipStack::set_preferred_line(",
        "void VoipStack::set_outgoing_line_(", "bool VoipStack::select_line(",
        "bool VoipStack::set_account(", "bool VoipStack::remove_account(",
        "bool VoipStack::load_registration_saved_(", "bool VoipStack::write_registration_saved_(",
        "bool VoipStack::save_registration_override_(", "bool VoipStack::reset_account(",
    ])
    copier = block(source, "template <size_t N>") if "template <size_t N>" in source else block(source, "template<size_t N>")
    prefix = r'''
#include "sip_registration.h"
#include "sip_account_view.h"
#include <array>
#include <cassert>
#include <cstring>
#include <cstdlib>
#include <memory>
#include <algorithm>
#include <vector>
#include <cstddef>
// Select only the storage allocation policy after the independent account
// declarations. The registration engine is unchanged and compiled normally.
#ifdef TEST_STORAGE_EXTERNAL
#define USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
#endif
using namespace esphome::voip_stack;
using nvs_handle_t=unsigned;constexpr int ESP_OK=0;
constexpr int NVS_READWRITE=1;
void nvs_close(unsigned){}
int nvs_open(const char*,int,unsigned* handle){*handle=1;return ESP_OK;}
std::vector<uint8_t> preferred_blob;
int nvs_erase_key(unsigned,const char*key){
 assert(std::string(key)=="preferred");preferred_blob.clear();return ESP_OK;
}
std::vector<uint8_t> flash_blob;bool fail_set=false,fail_commit=false,fail_allocate=false;
std::vector<void*> live_allocations;unsigned allocation_region=0,nvs_sets=0,nvs_commits=0;
int nvs_get_blob(unsigned,const char*key,void*data,size_t*size){
 if(std::string(key)=="preferred"){
  if(preferred_blob.empty()||*size<preferred_blob.size())return 1;
  std::memcpy(data,preferred_blob.data(),preferred_blob.size());*size=preferred_blob.size();return ESP_OK;
 }
 assert(std::string(key)=="accounts");if(flash_blob.empty())return 1;
 if(!data){*size=flash_blob.size();return 0;}
 if(*size<flash_blob.size()){*size=flash_blob.size();return 2;}
 std::memcpy(data,flash_blob.data(),flash_blob.size());*size=flash_blob.size();return 0;
}
int nvs_set_blob(unsigned,const char*key,const void*data,size_t size){
 if(std::string(key)=="preferred"){
  if(fail_set)return 3;
  auto*p=static_cast<const uint8_t*>(data);preferred_blob.assign(p,p+size);return ESP_OK;
 }
 assert(std::string(key)=="accounts");++nvs_sets;if(fail_set)return 3;
 auto*p=static_cast<const uint8_t*>(data);flash_blob.assign(p,p+size);return 0;
}
int nvs_commit(unsigned){++nvs_commits;if(fail_commit){fail_commit=false;return 4;}return 0;}
template<class T>struct RAMAllocator{
 enum{ALLOC_INTERNAL=1,ALLOC_EXTERNAL=2};unsigned region;
 explicit RAMAllocator(unsigned selected=ALLOC_INTERNAL):region(selected){}
 T*allocate(size_t n){
  allocation_region=region;if(fail_allocate)return nullptr;
  auto*p=static_cast<T*>(std::malloc(n*sizeof(T)));if(p)live_allocations.push_back(p);return p;
 }
 void deallocate(T*p,size_t){
  auto at=std::find(live_allocations.begin(),live_allocations.end(),p);
  assert(at!=live_allocations.end());live_allocations.erase(at);std::free(p);
 }
};
struct SipTransport {
 using AccountCommit=bool(*)(void*,const std::string&,const SipAccountConfig*);
 bool present=false;SipAccountConfig active;
 void initialize_registration(){}
 void set_registration_keepalive_interval(unsigned){}
 void set_registration_callback(void(*)(void*,const std::string&,RegistrationState,uint16_t),void*,int){}
 bool set_account(const SipAccountConfig&c,AccountCommit commit=nullptr,void*ctx=nullptr){
  if(commit&&!commit(ctx,c.id,&c))return false;active=c;present=true;return true;}
 bool remove_account(const std::string&id,AccountCommit commit,void*ctx,bool allow_missing=false){
  if(!present&&!allow_missing)return false;
  if(commit&&!commit(ctx,id,nullptr))return false;present=false;return true;}
};
struct VoipStack {
 REPLACE_ACCOUNT
 REPLACE_SAVED
 REPLACE_DELETER
 using RegistrationSavedPtr=std::unique_ptr<SavedRegistration,RegistrationSavedDeleter>;
 static RegistrationSavedPtr allocate_registration_saved_(const SavedRegistration* copy_from=nullptr);
 RegistrationSavedPtr registration_saved_=allocate_registration_saved_();
 unsigned registration_nvs_handle_=1;
 const SipAccountConfigView* registration_baseline_=nullptr;
 std::unique_ptr<std::vector<SipAccountConfig>> registration_cpp_baseline_;
 SipAccountConfig registration_baseline_at_(size_t i)const{
  return registration_cpp_baseline_?(*registration_cpp_baseline_)[i]:registration_baseline_[i].materialize();}
 bool registration_baseline_matches_(size_t i,const std::string&id)const{
  return registration_cpp_baseline_?(*registration_cpp_baseline_)[i].id==id:id==registration_baseline_[i].id;}
 void add_registration_account(const std::string&,const std::string&,uint16_t,const std::string&,const std::string&,
 const std::string&,const std::string&,const std::string&,uint16_t,bool,uint32_t,bool);
 size_t registration_baseline_count_=0;
 std::unique_ptr<SipTransport>transport_=std::make_unique<SipTransport>();
 std::string default_line_="direct",configured_line_="direct";
 int registration_dns_ready_callback_=0;
 static void registration_state_callback_(void*,const std::string&,RegistrationState,uint16_t);
 struct {void trigger(const std::string&,const char*,uint16_t){}}registration_state_trigger_;
 template<class F> void defer(F callback){callback();}
 unsigned registration_keepalive_interval_ms_=0;
 void initialize_registration_();
 bool get_account_snapshot(const std::string&id,SipAccountSnapshot*out){
  if(!transport_->present||transport_->active.id!=id)return false;
  out->config=transport_->active;out->registered=out->config.enabled;return true;
 }
 bool is_registered(const std::string&id){SipAccountSnapshot s;return get_account_snapshot(id,&s)&&s.registered;}
 bool resolve_selected_dial_target_(){return false;}
 void publish_destination_(){}
 void set_outgoing_line_(const std::string&);
 bool select_line(const std::string&);
 bool set_preferred_line(const std::string&);
 void reconcile_outgoing_line_(const std::string&);
 std::vector<std::string> changes;
 struct Callback {
   std::vector<std::string> &events;
   void call(const std::string &id){events.push_back(id);}
 } account_changed_callbacks_{changes};
 void publish_account_changed_(const std::string &id){changes.push_back(id);}
 bool load_registration_saved_();bool write_registration_saved_(const SavedRegistration&);
 bool save_registration_override_(const std::string&,const SipAccountConfig*,bool);
 bool reset_account(const std::string&);
 bool set_account(const SipAccountConfig&,bool persist=false);
 bool remove_account(const std::string&,bool persist=false);
};
'''.replace("REPLACE_ACCOUNT", saved_account).replace("REPLACE_SAVED", saved).replace("REPLACE_DELETER", deleter)
    main = r'''
SipAccountConfig account(std::string id){SipAccountConfig c;c.id=id;c.registrar=c.domain="pbx.example";c.username="100";c.password="test-only";return c;}
int main(){
 {
 VoipStack v;auto first=account("first");
 assert(live_allocations.size()==1);
#ifdef USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
 assert(allocation_region==RAMAllocator<int>::ALLOC_EXTERNAL);
#else
 assert(allocation_region==RAMAllocator<int>::ALLOC_INTERNAL);
#endif
 // A failed initial pool allocation still permits volatile provisioning.
 fail_allocate=true;
 {
  VoipStack without_pool;assert(!without_pool.registration_saved_);
  assert(without_pool.set_account(first,false));
  assert(!without_pool.set_account(first,true));
  assert(!without_pool.remove_account(first.id,true));
  assert(!without_pool.reset_account(first.id));
  assert(without_pool.transport_->present&&without_pool.transport_->active.id==first.id);
 }
 fail_allocate=false;assert(live_allocations.size()==1);
 assert(v.set_account(first,true));
 const auto *bytes=reinterpret_cast<const uint8_t*>(v.registration_saved_.get());
 const std::vector<uint8_t> overlay_before(bytes,bytes+sizeof(VoipStack::SavedRegistration));
 const auto flash_before=flash_blob;const auto sets_before=nvs_sets,commits_before=nvs_commits;
 auto replacement=first;replacement.password="replacement";
 fail_allocate=true;
 assert(!v.set_account(replacement,true));
 assert(!v.remove_account(first.id,true));
 assert(!v.reset_account(first.id));
 assert(v.changes==std::vector<std::string>{"first"});
 assert(std::memcmp(v.registration_saved_.get(),overlay_before.data(),overlay_before.size())==0);
 assert(flash_blob==flash_before&&nvs_sets==sets_before&&nvs_commits==commits_before);
 assert(v.transport_->present&&v.transport_->active.id==first.id&&v.transport_->active.password==first.password);
 assert(live_allocations.size()==1);
 assert(v.set_account(replacement,false));assert(v.transport_->active.password==replacement.password);
 assert(v.remove_account(first.id,false));assert(!v.transport_->present);
 assert(v.changes.size()==3&&v.changes.back()==first.id);
 assert(flash_blob==flash_before);
 fail_allocate=false;
 assert(v.set_account(first,false));
 assert(v.save_registration_override_(first.id,&first,false));assert(v.registration_saved_->accounts[0].used);
 auto before=flash_blob;fail_set=true;auto second=account("second");auto failed=first;failed.password="changed-test";
 assert(!v.save_registration_override_(failed.id,&failed,false));assert(flash_blob==before);fail_set=false;
 assert(live_allocations.size()==1);
 fail_commit=true;assert(!v.save_registration_override_(failed.id,&failed,false));assert(flash_blob==before);
 assert(live_allocations.size()==1);
 // Runtime-only removals free their whole config slot, rather than consuming it with a tombstone.
 assert(v.save_registration_override_(first.id,nullptr,true));
 assert(!v.registration_saved_->accounts[0].used);
 assert(v.save_registration_override_(second.id,&second,false));
 assert(v.save_registration_override_(second.id,nullptr,true));
 auto third=account("third");assert(v.save_registration_override_(third.id,&third,false));
 // Removing a YAML account uses only the separate bounded ID list.
 const SipAccountConfigView baseline[]{
  {"first","pbx.example","pbx.example","100","test-only","","",5060,5060,3600,false,true}};
 v.registration_baseline_=baseline;v.registration_baseline_count_=1;
 assert(v.save_registration_override_(first.id,nullptr,true));
 assert(std::string(v.registration_saved_->removed[0].data())=="first");
 assert(v.reset_account("first"));assert(v.registration_saved_->removed[0][0]==0);
 assert(v.transport_->present&&v.transport_->active.id=="first");
 // The incremental C++ builder retains the immutable rows before adding.
 if(SipRegistration::CAPACITY>1){
  v.add_registration_account("added","pbx.example",5060,"pbx.example","101","test","","",5060,false,3600,true);
  assert(v.registration_cpp_baseline_&&v.registration_baseline_count_==2);
  assert(v.registration_baseline_matches_(0,"first")&&v.registration_baseline_matches_(1,"added"));
 }
 // Clearing an orphan saved removal works even if no runtime account exists.
 v.transport_->present=false;v.registration_baseline_count_=0;
 std::strcpy(v.registration_saved_->removed[0].data(),"orphan");
 assert(v.reset_account("orphan"));assert(v.registration_saved_->removed[0][0]==0);
 assert(v.changes.size()==6&&v.changes.back()=="orphan");
 // Decode a valid on-flash pool of a different capacity without losing its account.
 const size_t header=offsetof(VoipStack::SavedRegistration,accounts);
 for(uint16_t old_count:{uint16_t(1),uint16_t(2),uint16_t(3),uint16_t(4)}){
  flash_blob.assign(header+old_count*sizeof(VoipStack::SavedRegistrationAccount)+old_count*33,0);
  uint32_t version=2;std::memcpy(flash_blob.data(),&version,4);
  std::memcpy(flash_blob.data()+4,&old_count,2);std::memcpy(flash_blob.data()+6,&old_count,2);
  VoipStack::SavedRegistrationAccount row{};row.used=1;std::strcpy(row.id,"restored");
  std::strcpy(row.registrar,"pbx.example");std::strcpy(row.domain,"pbx.example");std::strcpy(row.username,"100");
  std::memcpy(flash_blob.data()+header,&row,sizeof(row));
  VoipStack reboot;assert(reboot.load_registration_saved_());
  assert(reboot.registration_saved_->accounts[0].used&&std::string(reboot.registration_saved_->accounts[0].id)=="restored");
 }
 }
 assert(live_allocations.empty());
 {
 flash_blob.clear();preferred_blob.clear();
 VoipStack app;auto line=account("office");
 assert(app.set_account(line,true));const auto accounts=flash_blob;
 assert(!app.set_preferred_line("missing")&&preferred_blob.empty());
 fail_commit=true;assert(!app.set_preferred_line(line.id)&&preferred_blob.empty()&&app.default_line_=="direct");
 assert(app.set_preferred_line(line.id)&&app.default_line_=="office"&&app.changes.size()==2);
 const auto preferred=preferred_blob;
 assert(std::search(preferred.begin(),preferred.end(),line.password.begin(),line.password.end())==preferred.end());
 assert(app.set_preferred_line(line.id)&&app.changes.size()==2);
 assert(app.select_line("direct")&&app.changes.size()==3&&app.changes.back()=="direct");
 assert(flash_blob==accounts&&preferred_blob==preferred);
 VoipStack reboot;reboot.initialize_registration_();assert(reboot.default_line_=="office");
 line.enabled=false;assert(reboot.set_account(line,true));assert(!reboot.set_preferred_line(line.id));
 assert(reboot.default_line_=="office"&&preferred_blob==preferred);
 line.enabled=true;line.username="different";
 assert(reboot.set_account(line,true));assert(reboot.default_line_=="direct"&&preferred_blob.empty());
 preferred_blob=preferred; // Even if clearing the old key failed, a reused slot cannot inherit selection.
 VoipStack reassigned;reassigned.initialize_registration_();assert(reassigned.default_line_=="direct");
 assert(reassigned.set_preferred_line(line.id));
 assert(reassigned.reset_account(line.id)&&reassigned.default_line_=="direct"&&preferred_blob.empty());
 const SipAccountConfigView baseline[]{
  {"desk","pbx.example","pbx.example","200","test-only","","",5060,5060,3600,false,true}};
 VoipStack yaml;yaml.registration_baseline_=baseline;yaml.registration_baseline_count_=1;
 yaml.initialize_registration_();const auto before=flash_blob;
 assert(yaml.set_preferred_line("desk")&&flash_blob==before);
 VoipStack yaml_reboot;yaml_reboot.registration_baseline_=baseline;yaml_reboot.registration_baseline_count_=1;
 yaml_reboot.initialize_registration_();assert(yaml_reboot.default_line_=="desk");
 }
 {
 flash_blob.clear();preferred_blob.clear();
 auto extra=account("ha:2");
#ifdef USE_VOIP_HA_AUTO_REGISTER
 VoipStack app;app.configured_line_=app.default_line_="ha";
 assert(app.set_account(extra,true)&&app.changes.empty());
 VoipStack::registration_state_callback_(&app,extra.id,RegistrationState::DISABLED,0);
 assert(app.changes.size()==1&&app.set_preferred_line(extra.id)&&app.default_line_=="ha:2");
 assert(app.changes.size()==2&&app.select_line("direct"));
 VoipStack reboot;reboot.configured_line_=reboot.default_line_="ha";
 reboot.initialize_registration_();assert(reboot.default_line_=="ha:2");
 VoipStack::registration_state_callback_(&reboot,extra.id,RegistrationState::DISABLED,200);
 assert(reboot.default_line_=="ha:2"&&!preferred_blob.empty());
 fail_set=true;assert(!reboot.reset_account(extra.id));fail_set=false;
 assert(reboot.default_line_=="ha:2"&&!preferred_blob.empty());
 assert(reboot.reset_account(extra.id)&&reboot.default_line_=="ha:2");
 VoipStack::registration_state_callback_(&reboot,extra.id,RegistrationState::DISABLED,0);
 assert(reboot.default_line_=="ha"&&preferred_blob.empty());
 assert(reboot.changes.size()==2&&reboot.changes.back()==extra.id);
#else
 assert(!extra.valid()&&account("ha").valid());
#endif
 }
 assert(live_allocations.empty());
}
'''
    preferred = block(source, "struct SavedPreferredLine {") + ";"
    return prefix + copier + "\n" + preferred + "\n" + methods + "\n" + main


@pytest.mark.parametrize("capacity", [1, 2, 3, 4])
@pytest.mark.parametrize("external", [False, True], ids=["internal", "psram"])
def test_registration_overlay_storage_contracts(tmp_path, capacity, external):
    defines = tmp_path / "esphome/core/defines.h"
    defines.parent.mkdir(parents=True)
    defines.write_text("")
    cpp = tmp_path / "storage.cpp"
    cpp.write_text(storage_source())
    output = tmp_path / "storage"
    command = ["g++", "-std=c++17", "-g", "-Wall", "-Wextra", "-fsanitize=address,undefined",
        "-DUSE_ESPHOME_VOIP_REGISTRATION", f"-DVOIP_REGISTRATION_CAPACITY={capacity}",
        "-I", str(tmp_path), "-I", str(SOURCE), str(cpp), str(SOURCE / "sip_registration.cpp"), "-o", str(output)]
    if external:
        command.append("-DTEST_STORAGE_EXTERNAL")
    if capacity > 1:
        command.append("-DUSE_VOIP_HA_AUTO_REGISTER")
    result = subprocess.run(command, capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    result = subprocess.run([output], capture_output=True, text=True, timeout=5)
    assert result.returncode == 0, result.stderr
