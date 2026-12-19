"""Call-Info caller images belong to an accepted, registered dialog."""

import subprocess
import sys

import pytest

from test_multiaccount_autoanswer_runtime import compile_registered_application, registered_application_source
from test_refer_dialog_runtime import ROOT, SOURCE, block


@pytest.mark.parametrize("enabled", [True, False, None])
def test_caller_images_are_independent_of_ldap(tmp_path, enabled):
    text = (ROOT / "tests/minimal_no_text.yaml").read_text()
    text = text.replace("../esphome/components", str(ROOT / "esphome/components"))
    option = "" if enabled is None else f"  caller_images: {str(enabled).lower()}\n"
    text = text.replace("voip_stack:\n", "voip_stack:\n  ha_integration: false\n  registration: {}\n" + option)
    path = tmp_path / "device.yaml"
    path.write_text(text)
    result = subprocess.run(
        [sys.executable, "-m", "esphome", "compile", "--only-generate", str(path)],
        capture_output=True, text=True, timeout=120,
    )
    assert result.returncode == 0, result.stdout[-2000:] + result.stderr[-1000:]
    defines = next(tmp_path.rglob("defines.h")).read_text()
    assert ("USE_ESPHOME_VOIP_CALLER_IMAGES" in defines) == bool(enabled)
    assert "USE_ESPHOME_VOIP_CONTACT_PHOTO" not in defines
    assert "USE_ESPHOME_VOIP_DIRECTORY" not in defines


@pytest.fixture(scope="module", params=[True, False], ids=["on", "off"])
def image_binary(tmp_path_factory, request):
    folder = tmp_path_factory.mktemp("caller-images")
    code = registered_application_source()
    header = (SOURCE / "voip_stack.h").read_text()
    getters = "\n".join(block(header, f"const std::string &get_incoming_photo_{key}(") for key in ("url", "host"))
    code = code.replace("struct VoipStack {", """struct VoipStack {
#ifdef USE_ESPHOME_VOIP_CALLER_IMAGES
 SipCallerImage incoming_photo_;
""" + getters + "\n#endif\n")
    code = code.replace("struct SipTransport: SipPhoneTransport {",
                        "struct SipTransport: SipPhoneTransport {std::vector<uint32_t> paging_auto_answer_peers_;")
    code = code.replace("bool handle_update_(const std::string&,const sockaddr_in&){assert(false);return false;}",
                        "bool handle_update_(const std::string&,const sockaddr_in&);")
    code += block((SOURCE / "sip_dialog_dispatch.cpp").read_text(), "bool SipTransport::handle_update_(")
    code += block((SOURCE / "sip_flow_io.cpp").read_text(), "void SipTransport::accept_tcp_client_(")
    peer_helpers = (ROOT / "tests/fixtures/registration_transport.cpp").read_text()
    code += block(peer_helpers, "std::string pick(") + block(peer_helpers, "std::string account_refer(")
    code = code.replace("bool ignore_if_idle_or_stale_(const char*,const std::string&)const{return false;}",
                        "bool ignore_if_idle_or_stale_(const char*,const std::string&)const;")
    code += block((SOURCE / "voip_fsm.cpp").read_text(), "bool VoipStack::ignore_if_idle_or_stale_(")
    agent = "ESPHome-VoIP-Stack" + (" Call-Info-Icon/1" if request.param else "")
    code = code.replace("auto answer = response(requests[0], 200);",
                        f'assert(header_value(requests[0],"User-Agent")=="{agent}"); auto answer=response(requests[0],200);')
    code = '#include "sip_caller_image.h"\n#include "sip_answer_mode.h"\n' + code
    code += "\n" + (ROOT / "tests/fixtures/caller_images.cpp").read_text()
    flags = ["-DUSE_ESPHOME_VOIP_PAGING"]
    if request.param:
        flags.append("-DUSE_ESPHOME_VOIP_CALLER_IMAGES")
    return compile_registered_application(folder, code, *flags)


@pytest.mark.parametrize("transport", ["udp", "tcp"])
@pytest.mark.parametrize("scenario", [
    "automatic", "manual", "bad-url", "wrong-socket", "unbound", "alias", "expired",
    "proxy", "cancel", "busy", "update", "transfer", "pbx",
])
def test_authenticated_icon_follows_only_its_incoming_dialog(image_binary, transport, scenario):
    result = subprocess.run([image_binary, transport, scenario], capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, result.stderr
