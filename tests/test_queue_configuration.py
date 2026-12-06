"""SIP paging consent remains independent of retired HA group declarations."""

import importlib
import importlib.util
from pathlib import Path
import sys
import re
import subprocess

from esphome.core import CORE
import pytest

ROOT = Path(__file__).resolve().parents[1]
COMPONENT = ROOT / "esphome/components/voip_stack"


@pytest.fixture
def native(monkeypatch):
    CORE.reset()
    spec = importlib.util.spec_from_file_location("voip_queue_schema", COMPONENT / "__init__.py")
    module = importlib.util.module_from_spec(spec)
    monkeypatch.setitem(sys.modules, spec.name, module)
    spec.loader.exec_module(module)
    yield module
    CORE.reset()


def test_paging_auto_answer_requires_explicit_account_consent(native):
    registration = importlib.import_module(native.__name__ + ".registration")
    account = {"account_id": "pbx", "registrar": "192.0.2.1", "username": "desk", "password": "test"}
    assert registration.ACCOUNT_SCHEMA(account)["allow_paging_auto_answer"] is False
    assert registration.ACCOUNT_SCHEMA({**account, "allow_paging_auto_answer": True})["allow_paging_auto_answer"] is True


@pytest.mark.parametrize("paging", [False, True])
def test_paging_setup_compiles_with_real_base_transport_contract(tmp_path, paging):
    """Compile the actual setup call through its declared transport owner type."""
    core = tmp_path / "esphome/core"
    core.mkdir(parents=True)
    (core / "defines.h").write_text("#pragma once\n" + (
        "#define USE_ESPHOME_VOIP_PAGING\n" if paging else ""))
    source = (COMPONENT / "voip_stack.cpp").read_text()
    stack_header = (COMPONENT / "voip_stack.h").read_text()
    transport_header = (COMPONENT / "sip_transport.h").read_text()
    setup = source.split("bool VoipStack::setup_transport_()", 1)[1]
    gate = "#ifdef USE_ESPHOME_VOIP_PAGING\n" + setup.split("#ifdef USE_ESPHOME_VOIP_PAGING", 1)[1].split("#endif", 1)[0] + "\n#endif"
    owner = re.search(r"std::unique_ptr<SipPhoneTransport>\s+transport_;", stack_header).group()
    peers = re.search(r"std::vector<std::string>\s+paging_auto_answer_peers_;", stack_header).group()
    declaration = re.search(r"void set_paging_auto_answer_peers\([^;]+;", transport_header).group()
    cpp = tmp_path / "paging_setup_contract.cpp"
    cpp.write_text('''
#include <memory>
#include <vector>
#include "esphome/components/voip_stack/transport.h"
namespace esphome::voip_stack {
// Only the concrete setter declaration is needed; the base interface is real.
class SipTransport : public SipPhoneTransport { public:
#ifdef USE_ESPHOME_VOIP_PAGING
 DECLARATION
#endif
};
class VoipStack {
 OWNER
 PEERS
 void check_setup() {
 SETUP
 }
};
}
'''.replace("DECLARATION", declaration).replace("OWNER", owner).replace("PEERS", peers).replace("SETUP", gate))
    checked = subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-fsyntax-only",
        "-DUSE_ESP32", "-I", str(tmp_path), "-I", str(ROOT), str(cpp)],
        capture_output=True, text=True, timeout=20)
    assert checked.returncode == 0, checked.stderr
