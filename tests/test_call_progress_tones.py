"""Generate real ESPHome settings and run the actual signaling and RX owners on a host."""

import os
import subprocess
import sys

import pytest

from test_incoming_setup_runtime import incoming_source
from test_refer_dialog_runtime import block
from test_rx_playout_owner import COMPONENT, ROOT, owner_source


@pytest.mark.parametrize("plan", ["", "it", "GB", "OFF", "false", "invalid"])
def test_speaker_progress_options(tmp_path, plan):
    config = (ROOT / "tests/minimal_speaker_only.yaml").read_text().replace(
        "../esphome/components", str(ROOT / "esphome/components"))
    options = f"  tone_country: {plan}\n" if plan else ""
    options += '  on_call_progress:\n    - lambda: "if (code == 182) return;"\n'
    path = tmp_path / "phone.yaml"
    path.write_text(config.replace("voip_stack:\n", "voip_stack:\n" + options))
    result = subprocess.run([os.environ.get("ESPHOME_PYTHON", sys.executable), "-m", "esphome", "compile",
                             str(path), "--only-generate"], text=True, capture_output=True)
    if plan == "invalid":
        assert result.returncode and "tone_country" in result.stdout + result.stderr
        return
    assert result.returncode == 0, result.stdout + result.stderr
    source = next(tmp_path.rglob("main.cpp")).read_text()
    defines = next(tmp_path.rglob("defines.h")).read_text()
    assert "USE_ESPHOME_VOIP_PROGRESS_EVENTS" in defines and "get_call_progress_trigger" in source
    assert "USE_ESPHOME_VOIP_EARLY_MEDIA" in defines
    enabled = plan not in ("OFF", "false")
    assert ("USE_ESPHOME_VOIP_TONES" in defines) == enabled
    if enabled:
        assert f"ToneCountry::PLAN_{plan.upper() or 'ITU'}" in source


def run_host(folder, source):
    helper = folder / "esphome/core/helpers.h"
    helper.parent.mkdir(parents=True)
    (helper.parent / "defines.h").write_text("#pragma once\n")
    helper.write_text("namespace esphome {struct Mutex {};struct LockGuard {explicit LockGuard(Mutex&){}};}\n")
    cpp = folder / "phone.cpp"
    cpp.write_text('#include "esphome/components/voip_stack/call_progress_tones.h"\n' + source)
    binary = folder / "phone"
    build = subprocess.run(["g++", "-std=c++17", "-DUSE_ESP32", "-DUSE_ESPHOME_VOIP_STACK_SPEAKER",
                            "-DUSE_ESPHOME_VOIP_TONES", "-DUSE_ESPHOME_VOIP_EARLY_MEDIA",
                            "-DUSE_ESPHOME_VOIP_PROGRESS_EVENTS", "-fsanitize=undefined",
                            "-fno-sanitize-recover=all", "-I", str(folder), "-I", str(ROOT),
                            str(cpp), "-o", str(binary)], capture_output=True, text=True)
    assert build.returncode == 0, build.stderr
    subprocess.run([binary], check=True, timeout=10)


def test_progress_rejects_stale_events_and_only_180_rings(tmp_path):
    source = incoming_source().replace("struct VoipStack {", """struct VoipStack {
        std::atomic<ProgressTone> progress_tone_{ProgressTone::NONE};
        ProgressTone pending_end_tone_=ProgressTone::NONE;
        struct Progress {int last=0;void trigger(int status){last=status;}}call_progress_trigger_;
        std::atomic<uint32_t> audible_rx_revision_{UINT32_MAX},media_rx_queue_depth_{0};
        void stop_terminal_tone_(){}
        int wakes=0,rx_only=0;
        void notify_audio_tasks_(){++wakes;}
        void set_current_rx_audio_format_(const AudioFormat&){++rx_only;}
    """, 1)
    run_host(tmp_path, source + r"""
int main(){
  VoipStack phone;phone.call_state_=CallState::CALLING;phone.identity.call_id="outgoing";
  SipSignal response;response.call_id="old";response.type=SipSignalType::STATUS_180_RINGING;
  response.status_code=180;phone.on_sip_signal_received_(response);phone.drain();
  assert(phone.wakes==0 && phone.call_progress_trigger_.last==0);
  response.call_id="outgoing";response.type=SipSignalType::STATUS_PROGRESS;
  for(auto code:{181,182,183,199}){
    response.status_code=code;response.early_media=code==183;
    response.selected_rx_format=phone.rx_audio_formats_.formats[0];
    phone.on_sip_signal_received_(response);phone.drain();
    assert(phone.call_state_==CallState::CALLING && phone.progress_tone_==ProgressTone::NONE);
    assert(phone.call_progress_trigger_.last==code && phone.t.prepares==0);
  }
  assert(phone.rx_only==1);response.early_media=false;
  response.type=SipSignalType::STATUS_180_RINGING;response.status_code=180;
  phone.on_sip_signal_received_(response);phone.on_sip_signal_received_(response);
  assert(phone.wakes==1 && phone.call_state_==CallState::REMOTE_RINGING);
  assert(phone.progress_tone_==ProgressTone::RINGBACK);
  response.status_code=200;response.type=SipSignalType::STATUS_200_OK;
  response.selected_tx_format=phone.tx_audio_formats_.formats[0];
  response.media_source_changed=true;phone.on_sip_signal_received_(response);
  assert(phone.progress_tone_==ProgressTone::NONE && phone.call_state_==CallState::IN_CALL);
  assert(phone.rx_resets==1);
  phone.drain();assert(phone.call_progress_trigger_.last==199);
  for(unsigned status:{486,600,503,487,403}){
    VoipStack another;another.call_state_=CallState::CALLING;another.identity.call_id="outgoing";
    response.type=SipSignalType::FINAL_RESPONSE;response.status_code=status;
    another.on_sip_signal_received_(response);
    assert(another.pending_end_tone_==(status==503?ProgressTone::CONGESTION:
      (status==486||status==600)?ProgressTone::BUSY:ProgressTone::NONE));
  }
}
""")


def test_progress_uses_one_speaker_clock_and_respects_mute(tmp_path):
    source = owner_source().split("using Phase=")[0]
    source = source.replace("struct Speaker {", "struct Speaker {bool muted=false;bool get_mute_state(){return muted;}")
    source = source.replace("struct VoipStack {", """struct VoipStack {
      std::atomic<uint32_t> audible_rx_revision_{UINT32_MAX};
      ProgressOscillator progress_oscillator_;ToneCountry tone_country_=ToneCountry::PLAN_IT;
      std::atomic<ProgressTone> progress_tone_{ProgressTone::NONE};
      ProgressTone pending_end_tone_=ProgressTone::NONE;
      uint32_t terminal_tone_started_=0;uint16_t terminal_tone_ms_=0;
      void notify_audio_tasks_(){} void stop_terminal_tone_();
    """)
    source += block((COMPONENT / "voip_fsm.cpp").read_text(), "void VoipStack::stop_terminal_tone_(")
    run_host(tmp_path, source + r"""
int main(){
  uint8_t pcm[960]{};auto sound=[&](){return std::any_of(pcm,pcm+960,[](auto x){return x!=0;});};
  Speaker sink;sink.state=Speaker::RUNNING;VoipStack phone;phone.speaker_=&sink;
  phone.rx_audio_chunk_=pcm;phone.rx_audio_chunk_alloc_bytes_=sizeof(pcm);
  phone.reset_rx_audio_();auto rev=phone.rx_audio_revision_.load();assert(phone.prepare_rx_playout_());
  phone.progress_tone_=ProgressTone::RINGBACK;
  assert(phone.play_rx_preroll_(rev,10)&&sound()&&clock_ms==10);
  phone.volume_=0;assert(phone.play_rx_preroll_(rev,10)&&!sound());phone.volume_=1;
  sink.muted=true;assert(phone.play_rx_preroll_(rev,10)&&!sound());sink.muted=false;
  assert(phone.activate_rx_playout_()&&phone.activate_rx_playout_());
  assert(phone.play_rx_preroll_(rev,10)&&sound());
  phone.first_audio_received_=true;assert(!phone.play_rx_preroll_(rev,10));
  phone.play_silence_frame_(SilenceReason::NETWORK_GAP,0,rev);assert(!sound());
  phone.pending_end_tone_=ProgressTone::BUSY;phone.set_in_call_(false);phone.audio_devices_active_=false;
  assert(phone.transport.stops==1&&sink.stops==0&&phone.terminal_tone_ms_==1500);
  assert(phone.play_rx_preroll_(phone.rx_audio_revision_,10)&&sound());
  phone.stop_terminal_tone_();assert(phone.terminal_tone_ms_==0&&sink.stops==1);
  assert(phone.progress_tone_==ProgressTone::NONE);

  // The RTP worker runs before the loop drains a 183 event. Keep that
  // packet through activation, without treating it as playable media.
  phone.reset_rx_audio_();phone.first_audio_received_=false;phone.audio_devices_active_=true;
  uint8_t storage[16*960]{},network[960]{},remote[960]{};
  RtpJitterBuffer jitter(storage,960,16,4);
  phone.rx_jitter_buffer_=&jitter;phone.rx_network_chunk_=network;
  assert(phone.prepare_rx_playout_());rev=phone.rx_audio_revision_.load();
  phone.progress_tone_=ProgressTone::RINGBACK;
  auto receive=[&](unsigned n){
    phone.on_audio_received_({remote,960,uint16_t(n),n*480,true,false,pack_audio_format(phone.format)});
  };
  receive(0);assert(jitter.depth()==1&&phone.activate_rx_playout_());
  const auto before=sink.accepted;
  on_wait=[&](){if(sink.accepted!=before)throw Paused{};};
  try{phone.rx_task_();}catch(const Paused&){}
  assert(sink.accepted==before+960&&sound()&&phone.audible_rx_revision_!=rev);
  for(unsigned n=1;n<4;++n)receive(n);
  on_wait=[](){throw Paused{};};
  try{phone.rx_task_();}catch(const Paused&){}
  assert(jitter.depth()==0&&sound()&&phone.audible_rx_revision_!=rev);
  remote[200]=123;
  for(unsigned n=4;n<9;++n)receive(n);
  try{phone.rx_task_();}catch(const Paused&){}
  assert(phone.audible_rx_revision_==rev);
  phone.play_silence_frame_(SilenceReason::PREROLL,0,rev);assert(!sound());
  for(unsigned n=9;n<14;++n)receive(n);
  phone.first_audio_received_=false;phone.progress_tone_=ProgressTone::NONE;
  phone.begin_application_media_start_(VoipStack::ApplicationMediaStart::CONFIRM);
  assert(phone.call_state_==CallState::IN_CALL&&phone.first_audio_received_);
  try{phone.rx_task_();}catch(const Paused&){}
  assert(jitter.depth()==0);
}
""")


def test_waveform_clock_and_native_pcm_containers(tmp_path):
    run_host(tmp_path, (ROOT / "tests/fixtures/progress_waveforms.cpp").read_text())
