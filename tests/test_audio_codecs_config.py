"""Explicit codec declarations preserve order and gate generated dependencies."""
import importlib.util
import os
from pathlib import Path
import subprocess
import sys

import pytest
import yaml
from esphome import config_validation as cv

ROOT = Path(__file__).resolve().parents[1]


@pytest.fixture
def codec_schema(monkeypatch):
    spec = importlib.util.spec_from_file_location(
        "voip_audio_codec_schema", ROOT / "esphome/components/voip_stack/__init__.py"
    )
    module = importlib.util.module_from_spec(spec)
    monkeypatch.setitem(sys.modules, spec.name, module)
    spec.loader.exec_module(module)
    return module.PHONE_CODECS_SCHEMA


def pcm(rate, duration):
    return {"sample_rate": rate, "frame_ms": duration}


def test_codec_lists_preserve_each_direction_and_declared_preferences(codec_schema):
    result = codec_schema({"codecs": [{"codec": "pcm", "tx": [pcm(16000, 20), pcm(16000, 10)],
                                     "rx": [pcm(48000, 10), pcm(16000, 20), pcm(16000, 10)]}]})
    assert result["tx"]["sample_rate"] == 16000 and result["tx"]["frame_ms"] == 20
    assert [fmt["frame_ms"] for fmt in result["tx_formats"]] == [10]
    assert result["rx"]["sample_rate"] == 48000 and result["rx"]["frame_ms"] == 10
    assert [(fmt["sample_rate"], fmt["frame_ms"]) for fmt in result["rx_formats"]] == [(16000, 20), (16000, 10)]
    assert result["tx"]["pcm_format"] == "s16le" and result["tx"]["channels"] == 1


@pytest.mark.parametrize("declaration", [
    {}, {"codecs": []}, {"tx": pcm(16000, 20)},
    {"codecs": [{"codec": "pcm"}]},
    {"codecs": [{"codec": "pcm", "tx": [pcm(16000, 20)]}] * 2},
    {"codecs": [{"codec": "pcm", "tx": [{"sample_rate": 16000}]}]},
    {"codecs": [{"codec": "pcm", "tx": [pcm("auto", 20)]}]},
    {"codecs": [{"codec": "g722", "rx": [pcm(8000, 20)]}]},
    {"codecs": [{"codec": "g722", "rx": [pcm(16000, 16)]}]},
    {"codecs": [{"codec": "g722", "rx": [{**pcm(16000, 20), "channels": 2}]}]},
    {"codecs": [{"codec": "opus", "rx": [pcm(32000, 20)]}]},
    {"codecs": [{"codec": "opus", "rx": [pcm(16000, 32)]}]},
])
def test_invalid_or_implicit_codec_capabilities_are_rejected(codec_schema, declaration):
    with pytest.raises(cv.Invalid):
        codec_schema(declaration)


def test_one_way_and_mixed_codec_order_are_explicit(codec_schema):
    result = codec_schema({"codecs": [
        {"codec": "g722", "rx": [pcm(16000, 20), pcm(16000, 10)]},
        {"codec": "pcm", "rx": [pcm(16000, 20)]},
    ]})
    assert result["tx"] is None and result["tx_formats"] == []
    assert result["rx"]["codec"] == "g722"
    assert [fmt["codec"] for fmt in result["rx_formats"]] == ["g722", "pcm"]


@pytest.mark.parametrize(("g722", "variant"), [(False, "esp32s3"), (True, "esp32s3"), (True, "esp32s2")])
def test_real_codegen_gates_g722_and_pins_official_backend(tmp_path, g722, variant):
    config = yaml.safe_load((ROOT / "tests/minimal_speaker_only.yaml").read_text())
    if variant == "esp32s2":
        config["esp32"].update(board="esp32-s2-saola-1", variant=variant)
    config["external_components"][0]["source"] = str(ROOT / "esphome/components")
    config["voip_stack"]["audio"]["codecs"][0].pop("tx")
    if g722:
        config["voip_stack"]["audio"]["codecs"].append({"codec": "g722", "rx": [pcm(16000, 20)]})
    path = tmp_path / "codec.yaml"
    path.write_text(yaml.safe_dump(config, sort_keys=False))
    result = subprocess.run(
        [os.environ.get("ESPHOME_PYTHON", sys.executable), "-m", "esphome", "compile", str(path), "--only-generate"],
        capture_output=True, text=True, timeout=60,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    defines = next(tmp_path.rglob("defines.h")).read_text()
    assert "#define USE_ESPHOME_VOIP_STACK_PCM" in defines
    assert ("#define USE_ESPHOME_VOIP_STACK_G722" in defines) == g722
    assert "#define USE_ESPHOME_VOIP_STACK_OPUS" not in defines
    manifests = [p.read_text() for p in tmp_path.rglob("idf_component.yml")]
    assert any("espressif/esp_audio_codec" in text for text in manifests) == g722
    if g722:
        dependencies = [yaml.safe_load(text).get("dependencies", {}) for text in manifests]
        version = next(deps["espressif/esp_audio_codec"] for deps in dependencies if "espressif/esp_audio_codec" in deps)
        assert (version.get("version") if isinstance(version, dict) else version) == "2.7.0"


@pytest.mark.parametrize("direction", ["tx", "rx", "duplex", "shared", "media-only", "fallback-tx", "fixed", "raw-float", "raw-fixed"])
def test_opus_follows_esphome_audio(tmp_path, direction):
    """ESPHome owns Opus for both SIP and media, regardless of component order."""
    config = yaml.safe_load((ROOT / "tests/g722_duplex_base.yaml").read_text())
    config.update(esphome={"name": "native-opus"}, esp32={"board": "esp32-s3-devkitc-1",
                  "framework": {"type": "esp-idf"}}, psram={"mode": "octal"},
                  wifi={"ssid": "test-network", "password": "test-password"})
    config["external_components"][0]["source"] = str(ROOT / "esphome/components")
    codec = {"codec": "pcm" if direction == "media-only" else "opus"}
    for side, field, rate in (("tx", "microphone_source", 16000), ("rx", "speaker", 48000)):
        if direction in ("tx", "rx") and direction != side:
            del config["voip_stack"][field]
        else:
            codec[side] = [pcm(rate, 20)]
    if direction == "media-only":
        codec["rx"].append(pcm(16000, 20))
    config["voip_stack"]["audio"]["codecs"] = [codec]
    if direction == "fallback-tx":
        config["voip_stack"]["audio"]["codecs"].insert(0, {"codec": "pcm", "tx": [pcm(16000, 20)]})
    if direction in ("raw-float", "raw-fixed"):
        config["esp32"]["framework"]["sdkconfig_options"] = {
            "CONFIG_OPUS_FLOATING_POINT": "y" if direction == "raw-float" else "n"
        }
    if direction == "fixed":
        config["audio"] = {"codecs": {"opus": {"floating_point": False}}}
    if direction in ("shared", "media-only"):
        config = {"audio": {"codecs": {"opus": {"floating_point": True}}}, **config}
    path = tmp_path / "phone.yaml"
    path.write_text(yaml.safe_dump(config, sort_keys=False))
    result = subprocess.run(
        [os.environ.get("ESPHOME_PYTHON", sys.executable), "-m", "esphome", "compile", str(path), "--only-generate"],
        capture_output=True, text=True, timeout=60,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    defines = next(tmp_path.rglob("defines.h")).read_text()
    assert "#define USE_AUDIO_OPUS_SUPPORT" in defines
    assert ("#define USE_ESPHOME_VOIP_STACK_OPUS" in defines) == (direction != "media-only")
    manifest = next(tmp_path.rglob("src/idf_component.yml"))
    dependency = yaml.safe_load(manifest.read_text())["dependencies"]["esphome/micro-opus"]
    assert not isinstance(dependency, dict) or "git" not in dependency
    sdkconfig = next(tmp_path.rglob("sdkconfig*.esphomeinternal")).read_text()
    warning = "floating_point enabled can overflow voip_tx"
    assert (warning in result.stderr) == (direction in ("shared", "raw-float"))
    if direction in ("shared", "media-only", "raw-float"):
        assert "CONFIG_OPUS_FLOATING_POINT=y" in sdkconfig
    elif direction == "rx":
        assert "CONFIG_OPUS_FLOATING_POINT" not in sdkconfig
    else:
        assert "CONFIG_OPUS_FLOATING_POINT=n" in sdkconfig
