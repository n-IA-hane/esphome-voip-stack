"""Exercise the complete hosted-video owner without sockets or ESP tasks."""
from pathlib import Path
import os
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = Path(os.environ.get("VIDEO_PACING_SOURCE", ROOT / "esphome/components/voip_stack"))


@pytest.fixture(scope="module", params=["JPEG", "H264"])
def hosted_pacing_binary(tmp_path_factory, request):
    codec = request.param
    folder = tmp_path_factory.mktemp(f"hosted-pacing-{codec.lower()}")
    sdk = (ROOT / "tests/fixtures/video_host_sdk.h").read_text()
    marker = "inline int xSemaphoreTake(SemaphoreHandle_t value,unsigned ticks) {"
    sdk = sdk.replace(marker, r'''
namespace pacing_probe {
inline std::mutex mutex;
inline std::condition_variable cv;
inline bool blocked=false;
inline std::function<void()> before_wait;
}
''' + marker + r'''
  if(ticks==portMAX_DELAY && pacing_probe::before_wait) pacing_probe::before_wait();
''')
    original = "if(ticks==portMAX_DELAY) value->cv.wait(lock,[&]{return value->given;});"
    assert original in sdk
    sdk = sdk.replace(original, r'''if(ticks==portMAX_DELAY) {
    if(!value->given) {
      {std::lock_guard<std::mutex> note(pacing_probe::mutex);pacing_probe::blocked=true;}
      pacing_probe::cv.notify_one();
    }
    value->cv.wait(lock,[&]{return value->given;});
  }''')
    (folder / "video_host_sdk.h").write_text(sdk)
    for name in (
        "esphome/core/defines.h", "esphome/core/helpers.h", "esphome/core/log.h",
        "esphome/core/hal.h", "esp_system.h", "esp_heap_caps.h", "esp_timer.h",
        "lwip/sockets.h", "freertos/FreeRTOS.h", "freertos/task.h", "freertos/semphr.h",
    ):
        header = folder / name
        header.parent.mkdir(parents=True, exist_ok=True)
        header.write_text('#include "video_host_sdk.h"\n')
    binary = folder / "hosted-pacing"
    built = subprocess.run([
        "g++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-variable", "-Wno-unused-parameter", "-pthread",
        "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
        "-DUSE_ESP32", "-DUSE_ESPHOME_VOIP_STACK_VIDEO",
        "-DUSE_ESPHOME_VOIP_STACK_VIDEO_HOSTED_AUDIO_PACING",
        f"-DUSE_ESPHOME_VOIP_STACK_VIDEO_{codec}", "-I", str(folder), "-I", str(SOURCE),
        str(SOURCE / "video_rtp.cpp"),
        *([str(SOURCE / "rtp_jpeg.cpp")] if codec == "JPEG" else []),
        str(ROOT / "tests/fixtures/hosted_audio_pacing.cpp"),
        "-Wl,--wrap=socket", "-Wl,--wrap=sendto", "-o", str(binary),
    ], capture_output=True, text=True, timeout=60)
    assert built.returncode == 0, built.stdout + built.stderr
    return binary


@pytest.mark.parametrize("mode", ["disable-blocked", "disable-before-wait", "audio-resume", "stop", "video-disable"])
def test_audio_direction_controls_hosted_pacing(hosted_pacing_binary, mode):
    ran = subprocess.run([str(hosted_pacing_binary), mode], capture_output=True, text=True, timeout=10)
    assert ran.returncode == 0, ran.stdout + ran.stderr


def test_committed_audio_direction_reaches_existing_video_owner(tmp_path_factory):
    from test_transport_owner_lifecycle import build_transport_owner
    binary = build_transport_owner(tmp_path_factory, fixture="hosted_audio_direction_commit.cpp",
                                   video=True, hosted_audio_pacing=True)
    ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
    assert ran.returncode == 0, ran.stdout + ran.stderr
