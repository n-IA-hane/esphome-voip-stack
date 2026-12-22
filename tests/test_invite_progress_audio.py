"""Receive a network announcement without answering the call or sending audio."""
import subprocess

import pytest

from test_transport_owner_lifecycle import build_transport_owner


@pytest.fixture(scope="module")
def progress_endpoint(tmp_path_factory):
    return build_transport_owner(tmp_path_factory, fixture="invite_progress_audio.cpp",
                                 speaker=True, dtmf=True, video=True)


@pytest.mark.parametrize("transport", ["udp", "tcp"])
@pytest.mark.parametrize("scenario", [
    "progress", "media", "ringing-sdp", "fork", "cancel", "late-ok", "busy", "sendonly",
    "format-change", "invalid-answer", "unusable-progress",
])
def test_invite_progress_audio(progress_endpoint, transport, scenario):
    result = subprocess.run([progress_endpoint, transport, scenario], capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, result.stdout + result.stderr
