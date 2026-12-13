"""Generate real ESPHome builds without a network or a device."""

import os
from pathlib import Path
import subprocess
import sys

import pytest
import yaml

ROOT = Path(__file__).resolve().parents[1]
AUDIO = Path(os.environ.get("AUDIO_STACK_REPO", ROOT.parent / "esphome-audio-stack"))


@pytest.mark.parametrize("model", [None, "nsnet2", "nsnet3", "nsnet4"])
def test_call_filter_is_opt_in(tmp_path, model):
    if not (AUDIO / "esphome/components/esp_audio_stack/tx_nsnet.h").is_file():
        pytest.skip("Requires the coordinated ESP Audio Stack checkout")
    config = yaml.safe_load((ROOT / "tests/minimal_no_text.yaml").read_text())
    config["esphome"]["build_path"] = str(tmp_path / "build")
    config["psram"] = {"mode": "octal", "speed": "80MHz"}
    config.pop("i2s_audio")
    config["external_components"] = [
        {"source": str(ROOT / "esphome/components"), "components": ["voip_stack"]},
        {"source": str(AUDIO / "esphome/components"), "components": ["esp_audio_stack"]},
    ]
    config["esp_audio_stack"] = {
        "i2s_bclk_pin": "GPIO9", "i2s_lrclk_pin": "GPIO10", "i2s_din_pin": "GPIO11",
        "i2s_dout_pin": "GPIO12", "sample_rate": 16000, "output_sample_rate": 16000,
    }
    config["microphone"] = [{"platform": "esp_audio_stack", "id": "mic_main"}]
    phone = config["voip_stack"]
    phone.pop("microphone_source")
    phone["microphone"] = "mic_main"
    phone["audio"]["codecs"] = [{"codec": "pcm", "tx": [{"sample_rate": 16000, "frame_ms": 20}]}]
    if model:
        phone["tx_noise_suppression"] = model
    path = tmp_path / "test.yaml"
    path.write_text(yaml.safe_dump(config))
    proc = subprocess.run(
        [sys.executable, "-m", "esphome", "compile", "--only-generate", str(path)],
        capture_output=True, text=True, timeout=90,
    )
    if model == "nsnet4":
        assert proc.returncode and "tx_noise_suppression" in proc.stdout + proc.stderr
        return
    assert proc.returncode == 0, proc.stdout + proc.stderr
    src = tmp_path / "build/src"
    defines = (src / "esphome/core/defines.h").read_text()
    deps = yaml.safe_load((src / "idf_component.yml").read_text())["dependencies"]
    assert ("USE_AUDIO_STACK_TX_NSNET" in defines) == bool(model)
    assert ("audio_stack_nsnet" in deps) == bool(model)
    if model:
        sdk = next((tmp_path / "build").glob("sdkconfig.*esphomeinternal")).read_text()
        assert "CONFIG_SR_NSN_" + model.upper() + "=y" in sdk
        assert "CONFIG_LIBC_PICOLIBC_NEWLIB_COMPATIBILITY=y" in sdk
