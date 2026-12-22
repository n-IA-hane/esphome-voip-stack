"""Run the complete SipTransport with its real SIP/RTP task entries and sockets."""
from pathlib import Path
import subprocess
import os
import shlex

import pytest

from production_sip_source import transport_units

ROOT = Path(__file__).resolve().parents[1]
SOURCE = Path(os.environ.get("TRANSPORT_LIFECYCLE_SOURCE", ROOT / "esphome/components/voip_stack"))


def build_transport_owner(tmp_path_factory, fixture="transport_owner_lifecycle.cpp", video=False, registration=False, opus=False, speaker=False, dtmf=False, g722=False, hosted_audio_pacing=False):
    tmp_path = tmp_path_factory.mktemp("transport-lifecycle")
    sdk = (ROOT / "tests/fixtures/video_host_sdk.h").read_text()
    sdk = sdk.replace("struct HostTask { std::thread thread; };", """
struct HostTask { std::thread thread;std::mutex mutex;std::condition_variable cv;unsigned notifications=0; };
inline thread_local HostTask *current_task=nullptr;
inline std::vector<HostTask*> host_tasks;
inline void reap_host_tasks(){for(auto *task:host_tasks){task->thread.join();delete task;--video_probe::tasks;}host_tasks.clear();}
""")
    sdk = sdk.replace("inline BaseType_t xTaskCreatePinnedToCore", "inline unsigned scheduler_creations=0,scheduler_fail_at=0;\ninline BaseType_t xTaskCreatePinnedToCore")
    sdk = sdk.replace("  *out=new HostTask;", "  if(++scheduler_creations==scheduler_fail_at){*out=nullptr;return 0;}\n  *out=new HostTask;")
    sdk = sdk.replace("#include <thread>", "#include <thread>\n#include <vector>\n#include <array>")
    sdk = sdk.replace("(*out)->thread=std::thread([fn,context]{try{fn(context);}catch(const HostTaskFinished&){};});", """
  auto *task=*out;host_tasks.push_back(task);
  task->thread=std::thread([fn,context,task]{current_task=task;try{fn(context);}catch(const HostTaskFinished&){};});
""")
    sdk = sdk.replace(
        "assert(task);task->thread.join();delete task;--video_probe::tasks;",
        "if(!task)throw HostTaskFinished{};task->thread.join();host_tasks.erase(std::find(host_tasks.begin(),host_tasks.end(),task));delete task;--video_probe::tasks;"
        if video else "if(!task)throw HostTaskFinished{};std::abort();",
    )
    sdk = sdk.replace("inline void xTaskNotifyGive(TaskHandle_t) { std::abort(); }", """
inline void xTaskNotifyGive(TaskHandle_t task) {
 {std::lock_guard<std::mutex> lock(task->mutex);++task->notifications;}task->cv.notify_one();
}
""")
    sdk = sdk.replace("inline unsigned ulTaskNotifyTake(BaseType_t,unsigned) { std::abort(); }", """
inline unsigned ulTaskNotifyTake(BaseType_t clear,unsigned ticks) {
 auto *task=current_task;assert(task);std::unique_lock<std::mutex> lock(task->mutex);
 if(ticks==portMAX_DELAY)task->cv.wait(lock,[&]{return task->notifications>0;});
 else if(!task->cv.wait_for(lock,std::chrono::milliseconds(ticks),[&]{return task->notifications>0;}))return 0;
 auto result=task->notifications;if(clear)task->notifications=0;else --task->notifications;return result;
}
""")
    sdk += """
namespace esphome::network {
constexpr unsigned IP_ADDRESS_BUFFER_SIZE=48;
struct Address{bool is_ip4()const{return false;}void str_to(char*)const{}};
inline std::array<Address,0> get_ip_addresses(){return {};}
}
using portMUX_TYPE=std::mutex;
#define portMUX_INITIALIZER_UNLOCKED {}
#define portENTER_CRITICAL(p) (p)->lock()
#define portEXIT_CRITICAL(p) (p)->unlock()
"""
    if registration:
        sdk += (ROOT / "tests/fixtures/transport_registration_host_sdk.h").read_text()
    if dtmf:
        sdk += r'''
#include <cstring>
struct StaticQueue_t {std::mutex mutex;uint8_t *bytes=nullptr;unsigned depth=0,size=0,count=0,head=0;};
using QueueHandle_t=StaticQueue_t*;
inline QueueHandle_t xQueueCreateStatic(unsigned depth,unsigned size,uint8_t *bytes,StaticQueue_t *queue){queue->depth=depth;queue->size=size;queue->bytes=bytes;queue->count=queue->head=0;return queue;}
inline void xQueueReset(QueueHandle_t queue){std::lock_guard<std::mutex> lock(queue->mutex);queue->count=queue->head=0;}
inline unsigned uxQueueMessagesWaiting(QueueHandle_t queue){std::lock_guard<std::mutex> lock(queue->mutex);return queue->count;}
inline unsigned uxQueueSpacesAvailable(QueueHandle_t queue){std::lock_guard<std::mutex> lock(queue->mutex);return queue->depth-queue->count;}
inline BaseType_t xQueueSend(QueueHandle_t queue,const void *value,unsigned){std::lock_guard<std::mutex> lock(queue->mutex);if(queue->count==queue->depth)return 0;memcpy(queue->bytes+((queue->head+queue->count)%queue->depth)*queue->size,value,queue->size);++queue->count;return pdTRUE;}
inline BaseType_t xQueueReceive(QueueHandle_t queue,void *value,unsigned){std::lock_guard<std::mutex> lock(queue->mutex);if(!queue->count)return 0;memcpy(value,queue->bytes+queue->head*queue->size,queue->size);queue->head=(queue->head+1)%queue->depth;--queue->count;return pdTRUE;}
'''
    (tmp_path / "transport_host_sdk.h").write_text(sdk)
    for name in (
        "esphome/core/defines.h", "esphome/core/helpers.h", "esphome/core/log.h", "esphome/core/hal.h",
        "esphome/components/network/util.h", "esp_system.h", "esp_heap_caps.h", "esp_timer.h", "lwip/sockets.h",
        "freertos/FreeRTOS.h", "freertos/task.h", "freertos/portmacro.h", "freertos/semphr.h", "freertos/queue.h",
    ):
        header = tmp_path / name
        header.parent.mkdir(parents=True, exist_ok=True)
        header.write_text('#pragma once\n' if name == 'esphome/core/defines.h' else '#include "transport_host_sdk.h"\n')
    if registration:
        for name in ("lwip/dns.h", "lwip/tcpip.h", "mbedtls/md.h"):
            header = tmp_path / name
            header.parent.mkdir(parents=True, exist_ok=True)
            header.write_text('#include "transport_host_sdk.h"\n')
    units = transport_units(SOURCE)
    units.extend(SOURCE / name for name in ("sip_message.cpp", "sip_request_response.cpp", "sip_sdp.cpp", "sip_refer.cpp", "media_negotiator.cpp"))
    units.extend(unit for unit in sorted(SOURCE.glob("sip_dialog_*.cpp")) if unit not in units)
    if video:
        units.extend(SOURCE / name for name in ("video_rtp.cpp", "rtp_jpeg.cpp"))
    if registration:
        units.extend(SOURCE / name for name in ("sip_registration.cpp", "sip_registration_transport.cpp"))
    if dtmf:
        units.append(SOURCE / "sip_dtmf.cpp")
    g722_flags = []
    if g722:
        vendor = ROOT / "tests/fixtures/g722_esp_audio_codec_2_5_0"
        adapter = tmp_path / "g722_adapter.cpp"
        adapter.write_text('#define main unused_g722_reference_main\n#include "' + str(vendor / 'runtime.cpp') + '"\n')
        units.extend((SOURCE / "g722_rtp_codec.cpp", adapter))
        g722_flags = ["-DUSE_ESPHOME_VOIP_STACK_G722", "-I", str(vendor)]
    opus_flags = []
    if opus:
        units.append(SOURCE / "opus_rtp_codec.cpp")
        opus_flags = shlex.split(subprocess.check_output(["pkg-config", "--cflags", "--libs", "opus"], text=True))
    speaker_flags = []
    if speaker:
        location = os.environ.get("ESP_AUDIO_LIBS_SOURCE")
        if not location:
            pytest.fail("ESP_AUDIO_LIBS_SOURCE is required for the native PCM receive converter")
        library = Path(location)
        units.extend(library / name for name in (
            "src/resample/resampler.cpp", "src/resample/art_resampler.cpp",
            "src/resample/art_biquad.cpp", "src/quantization_utils.cpp",
            "src/memory_utils.cpp", "src/dsp/dsps_dotprod_f32_ansi.c",
        ))
        speaker_flags = ["-DUSE_ESPHOME_VOIP_STACK_SPEAKER", "-DUSE_ESPHOME_VOIP_EARLY_MEDIA",
                         "-I", str(library / "include")]
    binary = tmp_path / "transport-owner"
    built = subprocess.run([
        "g++", "-std=c++20" if speaker else "-std=c++17", "-O0" if video else "-O1", "-g1" if video else "-g", "-pthread", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
        "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie", "-DUSE_ESP32",
        "-DUSE_ESPHOME_VOIP_SIP_TRANSPORT", "-DUSE_ESPHOME_VOIP_STACK_PCM",
        *(["-DUSE_ESPHOME_VOIP_STACK_VIDEO_HOSTED_AUDIO_PACING"] if hosted_audio_pacing else []),
        *speaker_flags,
        *g722_flags,
        *(["-DUSE_ESPHOME_VOIP_STACK_OPUS"] if opus else []),
        *(["-DUSE_ESPHOME_VOIP_REGISTRATION"] if registration else []),
        *(["-DUSE_ESPHOME_VOIP_DTMF"] if dtmf else []),
        *(["-DUSE_ESPHOME_VOIP_STACK_VIDEO", "-DUSE_ESPHOME_VOIP_STACK_VIDEO_JPEG"] if video else []),
        "-I", str(tmp_path), "-I", str(ROOT), "-I", str(SOURCE),
        str(ROOT / "tests/fixtures" / fixture), *map(str, units), *(["-lcrypto"] if registration else []),
        *(["-lspandsp"] if g722 else []), *opus_flags, "-o", str(binary),
    ], capture_output=True, text=True, timeout=150)
    assert built.returncode == 0, built.stderr
    return binary


@pytest.fixture(scope="module")
def transport_lifecycle_binary(tmp_path_factory):
    return build_transport_owner(tmp_path_factory)


@pytest.mark.parametrize("mode", ["normal", "early-sip-exit", "startup-failure"])
def test_complete_transport_joins_workers_and_reuses_one_socket_reader(transport_lifecycle_binary, mode):
    ran = subprocess.run([transport_lifecycle_binary, mode], capture_output=True, text=True, timeout=15)
    assert ran.returncode == 0, ran.stdout + ran.stderr


@pytest.fixture(scope="module")
def audio_alias_history_binary(tmp_path_factory):
    return build_transport_owner(tmp_path_factory, fixture="audio_alias_history_owner.cpp")


@pytest.mark.parametrize("mode", ["shrink-restore", "retired-remap", "unprepared-alias", "unprepared-owner", "primary-change"])
def test_direction_only_alias_changes_reuse_committed_media(audio_alias_history_binary, mode):
    ran = subprocess.run([str(audio_alias_history_binary), mode], capture_output=True, text=True, timeout=15)
    assert ran.returncode == 0, ran.stdout + ran.stderr
