"""Production LDAP encoder/client against independent ASN.1 and ldaptor."""

from pathlib import Path
import os
import subprocess
import sys

import pytest

ROOT = Path(__file__).resolve().parents[1]


@pytest.fixture(scope="module")
def ldap_binary(tmp_path_factory):
    folder = tmp_path_factory.mktemp("ldap-native")
    return _compile_client(folder)


@pytest.fixture(scope="module")
def browse_binary(tmp_path_factory):
    folder = tmp_path_factory.mktemp("ldap-browse")
    defines = folder / "esphome/core/defines.h"
    defines.parent.mkdir(parents=True)
    defines.write_text("#pragma once\n#define USE_LDAP_DIRECTORY_BROWSE\n")
    return _compile_client(folder, "-DUSE_ESP32", "-I", str(folder))


def _compile_client(folder, *flags):
    binary = folder / "client"
    command = ["g++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
               "-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie", "-DUSE_ESPHOME_VOIP_CONTACT_PHOTO",
               *flags, "-I", str(ROOT),
               str(ROOT / "tests/test_ldap_directory_protocol.cpp"),
               str(ROOT / "esphome/components/ldap_directory/ldap_protocol.cpp"),
               str(ROOT / "esphome/components/ldap_directory/directory_contact.cpp"),
               str(ROOT / "esphome/components/phone_client/net_stream.cpp"), "-o", str(binary)]
    result = subprocess.run(command, capture_output=True, text=True, timeout=90)
    assert result.returncode == 0, result.stderr
    return binary


@pytest.fixture(scope="module")
def ldap_server():
    pytest.importorskip("ldaptor")
    process = subprocess.Popen([sys.executable, str(ROOT / "tests/ldap_reference_server.py")],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        port = process.stdout.readline().strip()
        assert port.isdigit(), process.stderr.read()
        yield port
    finally:
        process.terminate()
        process.communicate(timeout=10)


def execute(binary, *args):
    result = subprocess.run([str(binary), *args], capture_output=True, text=True, timeout=10,
                            env={**os.environ, "ASAN_OPTIONS": "detect_leaks=1:abort_on_error=1"})
    assert result.returncode == 0, result.stdout + result.stderr
    return result.stdout


def test_bounded_parser_framing_filters_mapping_and_sanitizers(ldap_binary):
    assert execute(ldap_binary, "unit").startswith("PASS")


@pytest.mark.parametrize("value,kind", [
    ("(cn=Alice)", "equalityMatch"), ("(cn=Alice*)", "substringFilter"),
    ("(cn=*)", "present"), ("(!(cn=Bob))", "notFilter"),
    ("(|(cn=Alice)(telephoneNumber=102))", "or"),
    ("(&(cn=*)(telephoneNumber>=100))", "and"),
])
def test_search_filter_wire_matches_independent_ldap3_encoder(ldap_binary, value, kind):
    from ldap3 import SUBTREE, DEREF_NEVER
    from ldap3.operation.search import search_operation
    from ldap3.protocol.rfc4511 import LDAPMessage
    from pyasn1.codec.ber.encoder import encode

    encoded = bytes.fromhex(execute(ldap_binary, "filter", value).strip())
    search = search_operation("ou=phonebook,dc=voip", value, SUBTREE, DEREF_NEVER,
                              ["uid", "cn", "displayName", "telephoneNumber", "labeledURI", "ou"],
                              64, 3, False, False, True)
    message = LDAPMessage()
    message["messageID"] = 9
    message["protocolOp"]["searchRequest"] = search
    assert encoded == encode(message)
    assert search["filter"].getName() == kind
    assert int(search["sizeLimit"]) == 64


def test_real_ldaptor_bind_substring_search_and_contact_mapping(ldap_binary, ldap_server):
    result = execute(ldap_binary, "wire", ldap_server, "(cn=A*)", "64", "fixture-password")
    assert result == "SUCCESS 1\n101|Alice|101|127.0.0.1|5060|1|sip_account\n"


def test_real_ldaptor_boolean_filter_and_multiple_result_frames(ldap_binary, ldap_server):
    result = execute(ldap_binary, "wire", ldap_server, "(|(cn=Alice)(telephoneNumber=102))", "64", "fixture-password")
    assert result.startswith("SUCCESS 2\n")
    assert "101|Alice|101" in result and "102|Bob|102" in result
    assert "device-a" not in result and "device-b" not in result


def test_real_ldaptor_rejects_wrong_bind_without_search(ldap_binary, ldap_server):
    assert execute(ldap_binary, "wire", ldap_server, "(cn=*)", "64", "incorrect") == "BIND_ERROR 49\n"


def test_real_ldaptor_empty_results_commit_empty_snapshot(ldap_binary, ldap_server):
    assert execute(ldap_binary, "wire", ldap_server, "(cn=Missing)", "64", "fixture-password") == "SUCCESS 0\n"


def _page(number, count, cookie, *, code=0, duplicate=False, malformed=False):
    from ldap3.protocol.rfc2696 import paged_search_control
    from ldap3.protocol.rfc4511 import LDAPMessage
    from pyasn1.codec.ber.encoder import encode

    data = bytearray()
    for index in range(count):
        result = LDAPMessage()
        result["messageID"] = number
        entry = result["protocolOp"]["searchResEntry"]
        entry["object"] = f"uid={number}-{index}"
        entry["attributes"][0]["type"] = "cn"
        entry["attributes"][0]["vals"][0] = f"Name {index}"
        data += encode(result)
    done = LDAPMessage()
    done["messageID"] = number
    result = done["protocolOp"]["searchResDone"]
    result["resultCode"] = code
    result["matchedDN"] = result["diagnosticMessage"] = ""
    if cookie is not None:
        control = paged_search_control(False, 900, cookie)
        if malformed:
            control["controlValue"] = bytes(control["controlValue"]) + b"\x00"
        done["controls"][0] = control
        if duplicate:
            done["controls"][1] = control
    return bytes(data) + encode(done)


def _browse(binary, response, size, scenario, count, code, buffer="fixed"):
    result = subprocess.run(
        [str(binary), "pages", buffer, str(size), scenario, str(count), str(code)],
        input=response, capture_output=True, timeout=10,
    )
    assert result.returncode == 0, result.stderr.decode(errors="replace")
    return result.stdout


@pytest.mark.parametrize("buffer", ["fixed", "dynamic"])
def test_nine_hundred_contacts_one_bounded_rfc2696_page_at_a_time(browse_binary, buffer):
    from ldap3.protocol.rfc2696 import RealSearchControlValue
    from ldap3.protocol.rfc4511 import LDAPMessage
    from pyasn1.codec.ber.decoder import decode

    cookies = [bytes(range(256))] + [bytes((0, i, 255)) for i in range(2, 15)] + [b""]
    response = b"".join(_page(n, 64 if n < 15 else 4, cookie) for n, cookie in enumerate(cookies, 1))
    requests = _browse(browse_binary, response, 64, "ok", 900, 0, buffer)
    for n, expected in enumerate([b"", *cookies[:-1]], 1):
        message, requests = decode(requests, asn1Spec=LDAPMessage())
        assert int(message["messageID"]) == n
        assert int(message["protocolOp"]["searchRequest"]["sizeLimit"]) == 0
        control, = message["controls"]
        assert str(control["controlType"]) == "1.2.840.113556.1.4.319"
        assert bool(control["criticality"])
        value, trailing = decode(bytes(control["controlValue"]), asn1Spec=RealSearchControlValue())
        assert not trailing and int(value["size"]) == 64 and bytes(value["cookie"]) == expected
    assert not requests


@pytest.mark.parametrize("scenario,rows,cookie,code,expected_count,expected_code", [
    ("missing", 0, None, 0, 1, 2),
    ("oversized", 0, bytes(257), 0, 1, 2),
    ("duplicate", 0, b"two", 0, 1, 2),
    ("malformed", 0, b"two", 0, 1, 2),
    ("limit", 3, b"two", 0, 3, 4),
    ("partial", 1, b"two", 4, 2, 4),
    ("unsupported", 0, None, 12, 1, 12),
    ("cancel", 1, b"", 0, 2, 2),
    ("invalid", 0, b"", 0, 1, 2),
    ("truncated", 0, b"two", 0, 1, 2),
    ("wrong-message", 0, b"two", 0, 1, 2),
])
def test_bad_second_page_never_publishes_a_cookie(
    browse_binary, scenario, rows, cookie, code, expected_count, expected_code
):
    responses = _page(1, 1, b"one\x00") + _page(
        3 if scenario == "wrong-message" else 2, rows, cookie, code=code,
        duplicate=scenario == "duplicate", malformed=scenario == "malformed",
    )
    if scenario == "truncated":
        responses = responses[:-1]
    requests = _browse(browse_binary, responses, 2, scenario, expected_count, expected_code)
    assert requests.count(b"1.2.840.113556.1.4.319") == (1 if scenario == "invalid" else 2)


def test_larger_than_one_page_is_refused_before_sending(browse_binary):
    assert not _browse(browse_binary, b"", 65, "oversize", 0, 2)
    assert execute(browse_binary, "unit").startswith("PASS")
