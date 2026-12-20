"""Compose actual account ownership, dialog dispatch and TCP/UDP socket methods."""

from production_sip_source import read_production_source
from pathlib import Path
import subprocess

import pytest

from test_refer_wire_runtime import wire_source
from test_refer_dialog_runtime import SOURCE, block


def conditional_body(header, begin):
    """Extract an outer feature body while preserving nested feature gates."""
    depth = 0
    position = begin
    for line in header[begin:].splitlines(keepends=True):
        directive = line.strip()
        if directive.startswith(("#if ", "#ifdef ", "#ifndef ")):
            depth += 1
        elif directive == "#endif":
            if depth == 0:
                return header[begin:position]
            depth -= 1
        position += len(line)
    raise AssertionError("unterminated outer feature body")


def registration_transport_source(*, full_invite=False):
    source = read_production_source(SOURCE / "sip_transport.cpp")
    header = (SOURCE / "sip_transport.h").read_text()
    adapter = (SOURCE / "sip_registration_transport.cpp").read_text()
    code = wire_source(full_invite=full_invite)
    # Match the production const account queries' mutable dialog lock.
    code = code.replace("tcp_tx_pending_mutex_,dialog_mutex_,media_lifecycle_mutex_;",
                        "tcp_tx_pending_mutex_,media_lifecycle_mutex_;mutable Mutex dialog_mutex_;")
    # Enable the new code after standard fixture includes have been declared.
    begin = header.index("  SipRegistration registration_;")
    members = conditional_body(header, begin)
    begin = header.index("  void initialize_registration();")
    public = conditional_body(header, begin)
    public = public.replace("void initialize_registration();", "")
    extra = public + "\n" + members + "\n"
    extra += next(line.strip() for line in header.splitlines() if " signaling_flows_();" in line) + "\n"
    if not full_invite:
        extra += r'''
 void emit_connection_change_(bool){++connection_losses;}
 unsigned connection_losses=0;
 bool close_tcp_dialog_();
 void handle_tcp_peer_loss_(SipTcpFlow*,uint32_t=0);
'''
    extra += r'''
 bool send_sip_tcp_record_(const std::string&s,int fd){return send_sip_tcp_record_(s.data(),s.size(),fd);}
'''
    code = code.replace("void handle_tcp_peer_loss_(SipTcpFlow*f){close_tcp_flow_(*f);}", "")
    code += "\nvoid SipTransport::invalidate_registration_dns_(size_t) {}\n"
    names = ["registration_flow_index_", "registration_socket_index_", "account_in_use_", "retire_registration_flow_", "set_account", "remove_account",
             "register_account", "is_registered", "prepare_account_line", "clear_account_line", "registration_ingress_",
             "retry_authenticated_request_", "remember_registration_routes_", "registration_send_view_"]
    for name in names:
        marker = next(line for line in adapter.splitlines() if "SipTransport::" + name + "(" in line)
        code += "\n" + block(adapter, marker)
    code += "\n#ifdef USE_VOIP_HA_AUTO_REGISTER\n" + block(adapter, "bool SipTransport::account_slot_available_(") + "\n#endif\n"
    if "SipTransport::signaling_flows_()" not in code:
        marker = next(line for line in adapter.splitlines() if "SipTransport::signaling_flows_()" in line)
        code += "\n" + block(adapter, marker)
    for marker in ["void SipTransport::handle_tcp_peer_loss_(", "bool SipTransport::close_tcp_dialog_("]:
        if marker not in code:
            code += "\n" + block(source, marker)
    code = code.replace("using SipTcpFlow=::SipTcpFlow;", "using SipTcpFlow=::SipTcpFlow;\n" + extra)
    code = code.replace("struct SipTransport: SipPhoneTransport {", "struct SipTransport: SipPhoneTransport {\n")
    prefix = '''#include "sip_registration.h"
#include "sip_account_view.h"
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
#include "sip_mwi.h"
using esphome::voip_stack::SipMwi;
using esphome::voip_stack::MessageWaitingState;
#ifdef USE_ESPHOME_VOIP_BLF
using esphome::voip_stack::BlfStatus;
using esphome::voip_stack::BlfStateInfo;
using esphome::voip_stack::BlfWatchConfig;
#endif
#endif
#include <openssl/evp.h>
#ifdef USE_VOIP_HA_AUTO_REGISTER
using esphome::voip_stack::MANAGED_ACCOUNT_LIMIT;
using esphome::voip_stack::is_managed_account_id;
using esphome::voip_stack::managed_account_index;
#endif
using esphome::voip_stack::SipRegistration;
using esphome::voip_stack::SipDigest;
using esphome::voip_stack::SipAccountConfig;
using esphome::voip_stack::SipAccountSummaries;
using esphome::voip_stack::SipAccountSnapshot;
using esphome::voip_stack::RegistrationState;
'''
    # The host fixture is global; production registration definitions keep
    # their normal namespace in the separately compiled translation unit.
    return prefix + code


def build_transport(root):
    defines = root / "esphome/core/defines.h"
    defines.parent.mkdir(parents=True)
    defines.write_text("")
    fixture = Path(__file__).parent / "fixtures/registration_transport.cpp"
    peers = (Path(__file__).parent / "fixtures/refer_wire_main.cpp").read_text().split("std::string begin(")[0]
    cpp = root / "transport.cpp"
    cpp.write_text(registration_transport_source(full_invite=True) + "\n" + peers + "\n" + fixture.read_text())
    output = root / "transport"
    result = subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-g", "-fsanitize=address,undefined",
        "-fno-omit-frame-pointer", "-DUSE_ESPHOME_VOIP_REGISTRATION", "-I", str(root), "-I", str(SOURCE.parents[2]), "-I", str(SOURCE),
        str(cpp), str(SOURCE / "sip_registration.cpp"), "-lcrypto", "-o", str(output)], capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    return output


@pytest.fixture(scope="module")
def registration_transport_binary(tmp_path_factory):
    return build_transport(tmp_path_factory.mktemp("sip-registration-transport"))


@pytest.mark.parametrize("scenario", ["authenticated-call", "foreign-flow", "atomic-change", "reset-missing", "refer-authenticated", "refer-direct-udp", "refer-direct-tcp", "record-route-syntax", "fork-recovery", "late-fork"])
@pytest.mark.parametrize("transport", ["udp", "tcp"])
def test_registration_dialog_contracts(registration_transport_binary, scenario, transport):
    result = subprocess.run([registration_transport_binary, scenario, transport], capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, result.stderr


@pytest.mark.parametrize("operation", ["replace", "remove"])
def test_contact_retirement_blocks_persistence_before_rejecting_account_changes(registration_transport_binary, operation):
    result = subprocess.run([registration_transport_binary, "contact-retirement-" + operation, "udp"],
                            capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, result.stderr


@pytest.mark.parametrize("target", ["udp", "tcp"])
def test_lost_account_connection_does_not_abort_a_valid_refer_candidate(registration_transport_binary, target):
    result = subprocess.run([registration_transport_binary, "refer-owner-loss-" + target, "tcp"], capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, result.stderr


@pytest.mark.parametrize("scenario", ["failed-flow-retry", "failed-flow-replace", "failed-flow-remove", "retired-flow-late-loss"])
def test_account_tcp_failed_pending_record_is_retired(registration_transport_binary, scenario):
    result = subprocess.run([registration_transport_binary, scenario, "tcp"], capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, result.stderr


@pytest.mark.parametrize("scenario", ["contact-next-hop", "proxy-next-hop", "route-next-hop", "challenge-transaction-hop"])
def test_confirmed_account_dialog_contact_proxy_and_route_are_distinct(registration_transport_binary, scenario):
    result = subprocess.run([registration_transport_binary, scenario, "udp"], capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, result.stderr


@pytest.mark.parametrize("status", [401, 407, 403, 486, 302])
@pytest.mark.parametrize("transport", ["udp", "tcp"])
def test_non_2xx_ack_copies_immutable_transaction_and_replays_on_original_hop(registration_transport_binary, status, transport):
    result = subprocess.run([registration_transport_binary, f"transaction-ack-{status}", transport], capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, result.stderr


@pytest.mark.parametrize("transport", ["udp", "tcp"])
def test_cancelled_invite_final_487_is_acked_and_replayed(registration_transport_binary, transport):
    result = subprocess.run([registration_transport_binary, "cancelled-invite-ack", transport], capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, result.stderr
