# Optional SIP registration

The VoIP component supports optional manually configured PBX accounts alongside
its direct HA route. Home Assistant can provision several SIP accounts on the same handset.
ESP-IDF is required. With neither `registration` nor
`ha_integration.auto_register` enabled, the firmware emits no
registration define, account pool, persistence state, DNS contexts or extra TCP
slot. All accounts use the shared SIP/SDP and media implementation.

```yaml
voip_stack:
  id: phone
  registration:
    max_accounts: 2
    accept_direct_calls: true
    default_line: direct
    accounts:
      - account_id: office
        registrar: pbx.example.org
        username: '100'
        password: !secret office_sip_password
        transport: udp
```

`max_accounts` is the compiled capacity, from 1 to 4, default 2. An empty account
list permits runtime provisioning and restores previously persisted overrides.
New incoming calls require a recognized PBX line by default. A call from the
signaling peer where a line is registered belongs to that line, whether the PBX
addresses it by extension or by text name. A target equal to a line's Contact
user or account username selects only that line, so a disabled or unregistered
line never passes its calls to another. With several lines on one peer, a call
that names none of them is rejected. To receive direct calls,
set `registration.accept_direct_calls: true`. A block containing only
this option enables manual direct calling without compiling the registration
engine when direct calls are its only use. An empty `registration: {}` block,
`accept_direct_calls: false` alone, or an explicit `max_accounts` keeps the
registrar available for runtime provisioning. Configured account actions,
registration triggers and BLF also retain it when direct calls are enabled.
Ordinary direct calls ring for manual answer, even when automatic answering is
enabled for registered lines.

The outgoing `default_line` defaults to `direct`;
when direct calls are explicitly disabled and exactly one account is configured,
that account becomes the default. A line selection made at runtime is volatile.

Each account has these fields:

| Field | Default or limit |
| --- | --- |
| `account_id` | Required, 1-32 letters, digits, dots, underscores or hyphens; `direct` is reserved |
| `registrar` | Required IPv4 address or DNS hostname, with port configured separately |
| `port` | 5060 |
| `domain` | Registrar hostname |
| `username` | Required literal SIP username, at most 64 UTF-8 bytes, without control characters or surrounding spaces |
| `password` | Required, at most 128 UTF-8 bytes |
| `auth_username` | SIP username |
| `proxy`, `proxy_port` | No explicit outbound proxy, 5060 |
| `transport` | `udp`, or `tcp` |
| `expires` | 3600 seconds, accepted range 30-86400 |
| `enabled` | true |

With automatic enrollment, assign the same handset on each SIP account in
**Physical phones**. The first line uses `ha`. Additional managed lines use
`ha:2` through `ha:4` within the compiled capacity. These IDs are reserved
for the native adapter. A manual line occupies one slot too. Each registration
renews independently, and the handset handles one conversation at a time.

An enabled manual account starts REGISTER through the existing SIP worker.
With `ha_integration.auto_register: true`, the managed `ha` account uses one
reserved slot in the same pool. Leave capacity for that account alongside
manual PBX accounts. HA delivers its configuration privately over the existing
ESPHome API connection. With a compatible HA integration, the username is the
ESPHome friendly name, including spaces and UTF-8, or the node name if no
friendly name is set. Use the effective name published by ESPHome, including
its native MAC suffix when enabled. SIP addresses encode the username on the
wire, while Digest and LDAP use its original value.

At startup the phone checks for a local IP address every second before its
first REGISTER. Once sent, the registration uses the normal retry policy.
The engine handles renewal, UDP retransmission, response deadlines, bounded retry, 401/407 Digest
and 423 minimum expiry. Supported Digest algorithms are MD5 and SHA-256,
including their session variants, with `qop=auth` or the legacy no-qop form.
Successful bindings must match the account Contact, including a verified
Via-derived mapped address when the registrar rewrites that Contact.

For UDP, the registration owner also learns the reachable endpoint from the
`received` and `rport` parameters in its correlated successful response. If it
differs from the advertised Contact, a separate REGISTER retires the old URI
with that Contact alone and a global `Expires: 0`. Only after the response
confirms its removal does a new REGISTER publish the observed URI. The owner
keeps its Call-ID and advances CSeq; no wildcard unregister is sent. This
preserves other devices, such as a desktop softphone with its own registration
Call-ID. Authentication and retries retain the pending retirement until it is
acknowledged. The new binding becomes usable only after its own acknowledgment.
A local non-NAT registration does not require an extra exchange.
If the registrar does not provide an observed mapping, an actual local address
change still retires the old local Contact and publishes the current one;
support for the optional `rport` extension is not required for this recovery.

This preserves a DNS registrar and virtual service address through NAT without
relaxing the registered-peer incoming check or enabling direct calls. The SIP
identity, domain, credentials and configured registrar remain unchanged. It
follows the same registration-session approach documented by
[PJSIP for Contact updates](https://docs.pjsip.org/en/latest/api/generated/pjsip/group/group__PJSUA__LIB__BASE.html).
The automatic Contact update applies to UDP; TCP keeps its existing flow policy.

YAML actions and conditions:

| Name | Arguments |
| --- | --- |
| `voip_stack.set_account` | `id`, `account` using the schema above, optional templatable `persist` (false) |
| `voip_stack.remove_account` | `id`, templatable `account_id`, optional templatable `persist` (false) |
| `voip_stack.reset_account` | `id`, templatable `account_id` |
| `voip_stack.register_account` | `id`, templatable `account_id` |
| `voip_stack.unregister_account` | `id`, templatable `account_id` |
| `voip_stack.select_line` | `id`, templatable `line` |
| `voip_stack.start_call_on_line` | `id`, templatable `target` and `line`; optional `send_video` and `receive_video` |
| `voip_stack.is_registered` | Condition with `id` and templatable `account_id` |

`on_registration_state` supplies `account_id`, `state` and integer `status_code`.
States are `disabled`, `registering`, `registered`, `unregistering`, `retry` and
`failed`. Delivery is deferred to the component main context.

When the existing native HA integration is enabled, it also exposes
`set_account`, `remove_account`, `reset_account`, `register_account`,
`unregister_account`, `select_line` and `start_call_on_line`. Native
`start_call_on_line` takes `dest`, `line`, `send_video` and `receive_video`.
The YAML action defaults omitted video arguments to configured native intent.
An explicit audio-only native command uses both booleans as `false`; receive-only
video uses `false, true` and requires a real sink. Camera privacy still gates
sending. Auto-enrollment also exposes the zero-argument `register_ha_account()`
action. The response-only native action `get_sip_accounts` returns the compiled
`capacity` and a list of configured `lines`. Each row includes `id`, `username`,
`registrar`, `state` and `selected`. Native `set_account` takes
`account_id`, `registrar`, `port`, `domain`, `username`, `password`,
`auth_username`, `proxy`, `proxy_port`, `transport`, `expires`, `persist`.
Empty `domain` uses `registrar`; empty `auth_username` uses `username`.
Native account provisioning enables the account. `unregister_account` changes
its current registration intent; this intent and runtime line selection are
not written to flash. The ESP creates Call-ID and originates the INVITE for
`start_call_on_line(dest, line, send_video, receive_video)`. Home Assistant observes the actual INVITE; it
does not supply SIP identity through a native command. Rebuild firmware and
update maintained HA packages together when retiring `start_call_via_ha`.

Registered targets accept a label/extension or a validated `sip:user@host:port`
URI, with a decoded public user up to 1024 UTF-8 bytes and up to 2048 encoded
bytes after normalization, preserving its authority and URI
parameters. `sips:`, control characters,
URI headers and unsupported transports are rejected. Selecting `direct` keeps
the existing phonebook/HA routing behavior. A new account call requires a current
binding. Line selection affects subsequent calls, without retargeting an active
dialog. REGISTER bindings and call dialogs have separate owners; accepted TCP
storage cannot claim a dialog before request validation and account policy.

Runtime `set_account` and `remove_account` are volatile unless `persist: true`
is explicitly supplied. Flash overrides take precedence over YAML rows after
restart. Persisted removal of a YAML account stores a tombstone. `reset_account`
erases that account's override/tombstone and restores its YAML row, or removes
an account that has no YAML row. Persistence failure leaves the current runtime
configuration unchanged. Unregister successfully before replacing credentials
or removing a bound account; active call/REFER/transaction owners also prevent
replacement. The C++ methods return success/failure; native API actions do not
provide a result response.

YAML account rows and strings remain an immutable Flash baseline. An incremental
C++ builder allocates owned baseline strings only if explicitly used. There is
one compiled runtime pool, no added task, and `max_accounts + 1` additional TCP
socket reservations, including the bounded accepted spare and the existing
transient accept/reject reserve. DNS uses bounded asynchronous IPv4 contexts and
publishes wake requests through the main owner, without BSD socket calls from
the lwIP callback.

Persistence reserves one `SavedRegistration` pool whenever registration is
compiled, including an empty YAML list, so saved runtime accounts can be restored.
`signaling_buffers_in_psram: true` selects strict external allocation; the default
selects strict internal allocation. Allocation failure preserves volatile YAML
registration and direct SIP; operations requiring the missing persistence pool
fail. Loading a prior four-slot NVS blob can allocate up to 4415 additional bytes
temporarily, even with a smaller compiled capacity.

The actual fixed-layout declarations measured on the host have these sizes:

| Compiled accounts | Saved pool / temporary heap stage | Pool plus stage during a commit |
| --- | --- | --- |
| 1 | 1112 bytes | 2224 bytes |
| 2 | 2212 bytes | 4424 bytes |
| 3 | 3312 bytes | 6624 bytes |
| 4 | 4412 bytes | 8824 bytes |

Persistent set/remove and reset allocate one temporary stage through the same
strict policy as the saved pool. RAII releases it on success and every failure.
Staging OOM returns false before NVS, overlay or runtime account mutation;
volatile provisioning still works without a saved pool. There is no additional
permanent staging pool and no capacity-sized local stack copy.

Ordinary native API execution owns persistence on ESPHome `loopTask`, not the
SIP worker. Before this storage correction, the 4412-byte four-account copy alone
occupied 53.86% of the default 8192-byte loop stack. GCC 16.2.1 host measurements
with `-O2 -fstack-usage`, without ASAN, reduced the save frame from 2272-5600
bytes across capacities 1-4 to 1200-1232 bytes. Reset commit frames changed from
2240-5552 to 1168-1184 bytes, with a 592-byte outer reset frame after correction.
The helper frame is 48 bytes. These are individual host function frames,
excluding nested NVS/API calls; they are not ESP ABI or stack high-water proof.

Before promotion, verify the exact target stack configuration and measure its
high-water, internal/DMA largest block, PSRAM and API/main-loop latency under
the same normal audio/video workload, including persistence operations and
failed commits at every supported compiled capacity. No stack-size increase or
hardware qualification is implied by the host tests.

Registration coexists with optional per-account MWI, BLF, managed HA account
provisioning and the LDAP directory provider. These features keep their own
compile-time configuration and use the existing account and SIP worker.
Voicemail audio is accessed through an ordinary SIP call or the HA interface;
MWI reports message state, not recordings.

Media follows the actual directional SDP offer and answer. OPTIONS discovery
is advisory and does not have to succeed before an INVITE. Registered status
does not impose a different codec or packet time on an otherwise compatible
phone. Keep real supported fallback formats for conventional PBXs; selecting a
preferred HA/ESP format does not add unsupported capacities to that endpoint.

## Log registration state from a packaged device

If your device YAML already imports a VoIP package, keep that `packages:` block
and add the following at the root, at the same indentation as `packages:`.
ESPHome [merges package settings](https://esphome.io/components/packages/) with
this mapping, so the package still supplies its component ID and media setup.
If a root `voip_stack:` block already exists, extend it instead of adding a
duplicate. Keep each manual account in the merged account list only once.

```yaml
voip_stack:
  ha_integration:
    auto_register: true
  registration:
    max_accounts: 2
    default_line: ha
    accounts:
      - account_id: fusion
        registrar: !secret fusion_registrar
        username: !secret fusion_sip_username
        password: !secret fusion_sip_password
        transport: udp
  on_registration_state:
    then:
      - lambda: |-
          ESP_LOGI("sip_accounts", "account=%s state=%s SIP=%d",
                   account_id.c_str(), state.c_str(), status_code);
```

The two slots hold the managed `ha` account and the manual `fusion` PBX account.
`default_line: ha` keeps HA as the outgoing default; use `start_call_on_line`
with `line: fusion` to select the PBX for an individual call. The callback is a
sibling of `registration`, not nested inside it, and receives `std::string`
values `account_id` and `state`, plus integer `status_code`.

With INFO logging enabled, a successful PBX registration can produce:

```text
account=fusion state=registered SIP=200
```

- `0`: a local state transition without a SIP response for that transition,
  such as starting registration.
- `registered` with `200`: the account's REGISTER binding was accepted.
- [`401`](https://www.rfc-editor.org/rfc/rfc3261.html#section-21.4.2): an initial
  Digest challenge is normal in the SIP exchange. Valid challenges are handled
  internally; this callback is not a log of every SIP response. A final
  `failed`/`401` needs investigation of the challenge and authentication exchange.
- [`403`](https://www.rfc-editor.org/rfc/rfc3261.html#section-21.4.4): the registrar
  refused the request. This alone does not prove a wrong password; check the
  account, domain, permissions and registrar logs.

The callback logs only account ID, state and status, without credentials.

## Reading the configured lines from C++

With `USE_ESPHOME_VOIP_REGISTRATION`, call
`size_t VoipStack::get_account_summaries(SipAccountSummaries &out, SipAccountRegistrars *registrars = nullptr) const`
on the ESPHome main loop. The first returned entries contain all configured
lines, including disabled accounts, runtime overrides and managed accounts. The fixed array holds `SipRegistration::CAPACITY`
entries. The default call takes one lock and allocates no heap memory.

Each entry owns its NUL-terminated `account_id` and `username`, plus
`registered`, `state`, `status_code` and `selected`. Pass the optional second
argument to copy registrar names under the same lock. Passwords and
authentication usernames stay private.

Call `set_preferred_line(id)` from the display to save a connected line for
future outgoing calls. The choice is tied to the SIP identity and survives
restart. The existing `select_line` action changes the running selection
until reboot. A line specified for one call takes precedence over either.

Use `registered` for connectivity. After a failed renewal a line
can remain registered until its binding expires. Expiry then reports the
change with the same retry state and last SIP status.

Read once when opening a view. Subscribe once with
`add_on_account_changed_callback` and a callback taking `const std::string &`
for the account ID. It runs on the main loop after configuration or
registration events, including removal and reset. Read the current list
again when visible. Rows can move after removal, so identify a line by ID.

This ESPHome boot lambda reports a retry only once the line is offline.

```cpp
#ifdef USE_ESPHOME_VOIP_REGISTRATION
id(phone).add_on_account_changed_callback([](const std::string &changed) {
  using namespace esphome::voip_stack;
  SipAccountSummaries lines{};
  const size_t count = id(phone).get_account_summaries(lines);
  for (size_t i = 0; i < count; ++i) {
    const auto &line = lines[i];
    if (changed == line.account_id && !line.registered && line.state == RegistrationState::RETRY)
      ESP_LOGD("phone", "Registration retry (SIP %u)", static_cast<unsigned>(line.status_code));
  }
});
#endif
```
