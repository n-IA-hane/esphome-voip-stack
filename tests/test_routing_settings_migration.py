"""Run the production persistence methods against a byte-exact legacy NVS record."""

from pathlib import Path
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[1]
COMPONENT = ROOT / 'esphome/components/voip_stack'


def method(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


@pytest.mark.parametrize('entities', [False, True])
def test_extension_migrates_without_restoring_or_overwriting_retired_memberships(tmp_path, entities):
    header = (COMPONENT / 'voip_stack.h').read_text()
    start = header.index('  struct StoredRoutingSettings {')
    record = header[start:header.index('  };', start) + 4]
    settings = (COMPONENT / 'voip_settings.cpp').read_text()
    production = '\n'.join(method(settings, 'void VoipStack::' + name) for name in (
        'load_routing_settings_()', 'save_routing_settings_()'))
    source = tmp_path / 'routing_storage.cpp'
    source.write_text(r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
#define ESP_LOGD(...) ((void)0)
const char *fnv1_hash(const char *key){return key;}
struct Preference {
 std::string key;
 static inline std::unordered_map<std::string,std::vector<uint8_t>> values;
 template<class T>bool load(T *out){
  auto it=values.find(key);if(it==values.end()||it->second.size()!=sizeof(T))return false;
  std::memcpy(out,it->second.data(),sizeof(T));return true;
 }
 template<class T>bool save(const T *in){
  const auto*p=reinterpret_cast<const uint8_t*>(in);values[key]={p,p+sizeof(T)};return true;
 }
};
struct Preferences {template<class T>Preference make_preference(const char *key){return {key};}};
Preferences preferences;Preferences *global_preferences=&preferences;
struct VoipStack {
 static constexpr uint8_t ROUTING_SETTINGS_VERSION=1;
 static constexpr size_t MAX_EXTENSION_BYTES=32;
 @RECORD@
 static_assert(sizeof(StoredRoutingSettings)==34,"Only the extension belongs in current NVS settings");
 Preference routing_settings_pref_;
 bool routing_settings_loaded_=false;
 std::string extension_;
 void set_extension(const std::string &value){extension_=value;}
 void load_routing_settings_();void save_routing_settings_();
};
@PRODUCTION@
int main(){
 auto&values=Preference::values;
 VoipStack fresh;fresh.set_extension("601");fresh.load_routing_settings_();
 assert(fresh.extension_=="601"&&values.empty());
 std::vector<uint8_t> legacy(516,0x71);legacy[0]=1;
 std::memset(legacy.data()+1,0,33);std::memcpy(legacy.data()+1,"301",3);
 values["voip_stack_routing_settings"]=legacy;
 values["voip_stack_queues_settings"]={1,2,3,4};
 const auto queues=values["voip_stack_queues_settings"];
 VoipStack first;first.load_routing_settings_();assert(first.extension_=="301");
 assert(values.count("voip_stack_extension_settings"));
 assert(values["voip_stack_extension_settings"].size()==34);
 assert(values["voip_stack_routing_settings"]==legacy);
 assert(values["voip_stack_queues_settings"]==queues);
 first.set_extension("402");first.save_routing_settings_();
 VoipStack second;second.load_routing_settings_();assert(second.extension_=="402");
 assert(values["voip_stack_routing_settings"]==legacy);
 assert(values["voip_stack_queues_settings"]==queues);
 values.erase("voip_stack_extension_settings");
 values["voip_stack_routing_settings"][0]=9;
 const auto unknown=values["voip_stack_routing_settings"];
 VoipStack unsupported;unsupported.set_extension("701");unsupported.load_routing_settings_();
 assert(unsupported.extension_=="701");
 assert(!values.count("voip_stack_extension_settings"));
 assert(values["voip_stack_routing_settings"]==unknown);
}
'''.replace('@RECORD@', record).replace('@PRODUCTION@', production))
    binary = tmp_path / 'routing_storage'
    flags = ['-DUSE_TEXT', '-DUSE_SWITCH'] if entities else []
    built = subprocess.run(['g++', '-std=c++17', '-Wall', '-Wextra', '-Werror', *flags,
                            str(source), '-o', str(binary)], capture_output=True, text=True)
    assert built.returncode == 0, built.stderr
    result = subprocess.run([binary], capture_output=True, text=True, timeout=5)
    assert result.returncode == 0, result.stderr
