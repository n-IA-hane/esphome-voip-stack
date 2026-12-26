"""The real microphone callback must filter interleaved channels independently."""

from pathlib import Path
import os
import sys
import yaml
import subprocess

import pytest
from test_refer_dialog_runtime import block

ROOT = Path(__file__).resolve().parents[1]
COMPONENT = ROOT / "esphome/components/voip_stack"


@pytest.mark.parametrize("dc", [False, True])
@pytest.mark.parametrize("channels", [1, 2])
def test_dc_filter_preserves_channel_identity_across_callback_boundaries(tmp_path, channels, dc):
    source = (COMPONENT / "voip_audio.cpp").read_text()
    header = (COMPONENT / "voip_stack.h").read_text()
    guard = "#ifdef USE_ESPHOME_VOIP_STACK_DC_OFFSET_REMOVAL"
    start = header.index(guard, header.index("bool buffers_in_psram_"))
    fields = header[start:header.index("#endif", start)+6]
    fsm = (COMPONENT / "voip_fsm.cpp").read_text()
    reset = block(fsm, "void VoipStack::set_in_call_(")
    reset = reset[reset.index(guard, reset.index("start_speaker_for_current_rx_")):]
    reset = reset[:reset.index("#endif")+6]
    code = r'''
#include "esphome/components/voip_stack/audio_core_audio_utils.h"
#include "esphome/components/voip_stack/sip_types.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <vector>
using namespace esphome;using namespace esphome::voip_stack;
struct VoipStack {
 void *mic_buffer_=this;int16_t scratch[511]{};
 std::atomic<int16_t*>mic_converted_{scratch};std::atomic<float>mic_gain_{1};
 AudioFormat tx_audio_format_;
 FIELDS
 std::vector<int16_t> output;
 bool is_tx_stream_ready_()const{return true;}
 size_t tx_audio_chunk_alloc_bytes_=sizeof(scratch);
 bool write_mic_buffer_(const uint8_t*p,size_t n){auto*s=reinterpret_cast<const int16_t*>(p);output.insert(output.end(),s,s+n/2);return true;}
 void on_microphone_data_(const uint8_t*,size_t);
 void reset_call(){
RESET
 }
};
'''.replace("FIELDS", fields).replace("RESET", reset)
    code += block(source, "void VoipStack::on_microphone_data_(")
    code += r'''
int main(int argc,char**argv){
 const unsigned channels=std::stoi(argv[1]);VoipStack phone;phone.tx_audio_format_.channels=channels;
#ifdef USE_ESPHOME_VOIP_STACK_DC_OFFSET_REMOVAL
 phone.dc_offset_removal_=true;
#else
 phone.mic_gain_.store(2.0f);
#endif
 for(unsigned call=0;call<2;++call){
  phone.reset_call();phone.output.clear();DcBlockerState expected[2];
  std::vector<int16_t> input(20000),reference;
  for(size_t i=0;i<input.size();++i){
   const unsigned ch=i%channels;input[i]=ch?0:1000+int(i%7);
#ifdef USE_ESPHOME_VOIP_STACK_DC_OFFSET_REMOVAL
   reference.push_back(expected[ch].process(input[i]));
#else
   reference.push_back(input[i]*2);
#endif
  }
  // An odd number of samples splits a stereo frame across callbacks.
  size_t offset=0;for(size_t chunk:{1U,101U,513U,5001U,14384U}){
   phone.on_microphone_data_(reinterpret_cast<uint8_t*>(input.data()+offset),chunk*2);offset+=chunk;
  }
  assert(offset==input.size());
  assert(phone.output==reference&&"DC filtering must never share history between microphone channels");
 }
}
'''
    path = tmp_path / "dc.cpp"
    path.write_text(code)
    binary = tmp_path / "dc"
    flags = ["-DUSE_ESPHOME_VOIP_STACK_DC_OFFSET_REMOVAL"] if dc else []
    result = subprocess.run(["g++", "-std=c++17", *flags, "-DUSE_ESPHOME_VOIP_STACK_MIC", "-I", str(ROOT), str(path), "-o", str(binary)], capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    result = subprocess.run([str(binary), str(channels)], capture_output=True, text=True)
    assert result.returncode == 0, result.stderr


@pytest.mark.parametrize("dc", [None, False, True])
def test_codegen_selects_dc_filter_for_enabled_microphone_only(tmp_path, dc):
    config = yaml.safe_load((ROOT / "tests/minimal_no_text.yaml").read_text())
    config["external_components"][0]["source"] = str(ROOT / "esphome/components")
    if dc is not None:
        config["voip_stack"]["dc_offset_removal"] = dc
    path = tmp_path / "dc.yaml"
    path.write_text(yaml.safe_dump(config, sort_keys=False))
    result = subprocess.run(
        [os.environ.get("ESPHOME_PYTHON", sys.executable), "-m", "esphome", "compile", str(path), "--only-generate"],
        capture_output=True, text=True, timeout=60,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    defines = next(tmp_path.rglob("defines.h")).read_text()
    assert ("#define USE_ESPHOME_VOIP_STACK_DC_OFFSET_REMOVAL" in defines) == bool(dc)
    main = next(tmp_path.rglob("main.cpp")).read_text()
    assert ("phone->set_dc_offset_removal(true)" in main) == bool(dc)
