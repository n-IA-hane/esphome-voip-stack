"""Capture-derived public fixtures use documentation endpoints and valid hashes."""

import hashlib
import ipaddress
import json
from pathlib import Path
import re

import pytest

FIXTURES = Path(__file__).parent / "fixtures"
DOCUMENTATION_NETWORKS = tuple(map(ipaddress.ip_network, (
    "192.0.2.0/24", "198.51.100.0/24", "203.0.113.0/24",
)))
REVIEWED = (
    *sorted(FIXTURES.glob("captured_home_video_off/*.sdp")),
    *sorted(FIXTURES.glob("captured_qa_video_reoffer/*.sdp")),
    FIXTURES / "park_inactive_video_offer.json",
    FIXTURES / "registration_engine.cpp",
    FIXTURES / "mwi_request_storage.cpp",
)


@pytest.mark.parametrize("path", REVIEWED, ids=lambda path: str(path.relative_to(FIXTURES)))
def test_capture_derived_fixture_addresses_are_documentation_or_loopback(path):
    addresses = re.findall(r"(?<![\w.])(?:\d{1,3}\.){3}\d{1,3}(?![\w.])", path.read_text())
    assert addresses, path
    for literal in addresses:
        address = ipaddress.ip_address(literal)
        assert address.is_loopback or any(address in network for network in DOCUMENTATION_NETWORKS), path


def test_capture_provenance_identifies_published_crlf_bytes():
    folder = FIXTURES / "captured_home_video_off"
    provenance = json.loads((folder / "provenance.json").read_text())
    assert set(provenance["bodies"]) == {path.stem for path in folder.glob("*.sdp")}
    for name, entry in provenance["bodies"].items():
        body = (folder / (name + ".sdp")).read_bytes()
        assert body.startswith(b"v=0\r\n")
        assert b"\n" not in body.replace(b"\r\n", b"")
        assert entry["sha256"] == hashlib.sha256(body).hexdigest()
        assert entry["bytes"] == len(body)
