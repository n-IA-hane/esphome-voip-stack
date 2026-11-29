# Capture-derived regression fixtures

`captured_home_video_off/`, `captured_qa_video_reoffer/`, and
`park_inactive_video_offer.json` retain captured SDP negotiation facts with
synthetic endpoint data. Their addresses use RFC 5737 documentation networks,
origin session IDs are synthetic, and nonzero captured RTP/RTCP ports are
shifted by 2000. Rejected media port zero remains zero. Corresponding peer
identities stay equal across messages, distinct peers stay distinct, and
session versions, codec/PT order, timing, directions and RTP/RTCP relationships
are preserved. Host replay adapts these documentation endpoints to loopback.

`captured_home_video_off/provenance.json` hashes the anonymized bytes, including
CRLF line endings. Frame numbers refer to the original capture. The original
capture fingerprint is omitted because it does not identify the published
anonymized bytes.

The capture-derived registration retirement case and its NAT variants in
`registration_engine.cpp` use synthetic SIP accounts, a registrar under
`example.org`, documentation addresses and a synthetic unrelated TCP contact
port. SIP port 5060 remains the standard protocol port. Contact ownership,
local versus observed addresses, UDP versus TCP, expiry grants, response
ordering and retry times are preserved.

`mwi_request_storage.cpp` uses a synthetic terminal name with the same length
as its original input, retaining the allocation workload and transaction
storage assertions. Its peer and local endpoint remain distinct.

New captured fixtures must anonymize identities and network endpoints before
being committed. Use RFC 5737 networks and reserved example domains, preserve
endpoint relationships and protocol fields, and hash the published bytes.
