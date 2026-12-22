"""A ringtone is selected only by an accepted, manually ringing INVITE."""

import subprocess
import sys
import wave

import pytest

from test_multiaccount_autoanswer_runtime import compile_registered_application, registered_application_source
from test_refer_dialog_runtime import ROOT, SOURCE, block


def _generate(folder, option):
    with wave.open(str(folder / "door.wav"), "wb") as stream:
        stream.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
        stream.writeframes(bytes(3200))
    text = (ROOT / "tests/minimal_no_text.yaml").read_text()
    text = text.replace("../esphome/components", str(ROOT / "esphome/components"))
    mapping = f"  distinctive_ringtones: {option}\n" if option else ""
    text = text.replace("voip_stack:\n", "voip_stack:\n  ha_integration: false\n" + mapping)
    path = folder / "device.yaml"
    path.write_text(text + "\naudio_file:\n  - id: door\n    file: door.wav\n")
    return subprocess.run(
        [sys.executable, "-m", "esphome", "compile", "--only-generate", str(path)],
        capture_output=True, text=True, timeout=100,
    )


@pytest.mark.parametrize("option", ["", "{}", "{Sales: door, ringtone-2: door}"])
def test_ringtone_table_is_optional_and_independent_of_registration(tmp_path, option):
    result = _generate(tmp_path, option)
    assert result.returncode == 0, result.stdout[-1500:] + result.stderr[-1000:]
    enabled = "Sales" in option
    defines = next(tmp_path.rglob("defines.h")).read_text()
    assert ("USE_ESPHOME_VOIP_DISTINCTIVE_RINGTONES" in defines) == enabled
    assert "USE_ESPHOME_VOIP_REGISTRATION" not in defines
    cpp = next(tmp_path.rglob("main.cpp")).read_text()
    assert ("set_distinctive_ringtones(" in cpp) == enabled
    if enabled:
        assert '.key = "sales"' in cpp and '.key = "ringtone-2"' in cpp
        assert cpp.count('.url = "audio-file://door"') == 2


@pytest.mark.parametrize("option", [
    "{sales: door, SALES: door}", "{ring: missing_file}", "{ring: 'https://invalid.example/file'}",
    "{alert-autoanswer: door}", "{Call_Paging_1: door}", "{auto_pickup: door}", "{Intercom: door}",
    "{answer-after: door}", "{_sale: door}", "{'bad key': door}", "{" + "a" * 33 + ": door}",
])
def test_ringtone_table_rejects_ambiguous_or_unsafe_mappings(tmp_path, option):
    result = _generate(tmp_path, option)
    assert result.returncode != 0
    assert "distinctive_ringtones" in result.stdout + result.stderr


@pytest.fixture(scope="module")
def ringtone_binary(tmp_path_factory):
    code = registered_application_source()
    header = (SOURCE / "voip_stack.h").read_text()
    code = code.replace(block(code, "bool is_ringing()const"), block(header, "bool is_ringing("))
    code = code.replace("struct VoipStack {", "struct VoipStack { const char *incoming_ringtone_{nullptr};"
                        + block(header, "const char *get_ringtone_url("))
    code = code.replace("struct SipTransport: SipPhoneTransport {",
                        "struct SipTransport: SipPhoneTransport { SipRingtoneTable ringtones_;"
                        "std::vector<uint32_t> paging_auto_answer_peers_;")
    code += block((SOURCE / "sip_flow_io.cpp").read_text(), "void SipTransport::accept_tcp_client_(")
    code = '#include "sip_answer_mode.h"\n' + code
    code += (ROOT / "tests/fixtures/distinctive_ringtones.cpp").read_text()
    return compile_registered_application(tmp_path_factory.mktemp("ringtone"), code,
                                          "-DUSE_ESPHOME_VOIP_PAGING", "-DUSE_ESPHOME_VOIP_DISTINCTIVE_RINGTONES")


@pytest.mark.parametrize("transport", ["udp", "tcp"])
def test_ringtone_belongs_to_the_current_offer(ringtone_binary, transport):
    result = subprocess.run([ringtone_binary, transport], capture_output=True, text=True, timeout=15)
    assert result.returncode == 0, result.stderr
