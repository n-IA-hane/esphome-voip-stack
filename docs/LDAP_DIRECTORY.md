# LDAP directory

`ldap_directory` is the standard directory provider for the existing VoIP
phonebook. Static contacts remain available alongside it. Omit the component
for a static-only installation; no directory worker, connection,
stage buffer or provider table is then included.

```yaml
external_components:
  - source: github://n-IA-hane/esphome-voip-stack@main
    components: [voip_stack, ldap_directory, phone_client]

ldap_directory:
  id: directory
  voip_stack_id: phone
  host: ldap.example.test
  port: 636
  tls: true
  username: uid=reader,ou=accounts,dc=example
  password: !secret directory_password
  base_dn: ou=phonebook,dc=example
```

The existing `voip_stack` component must be configured separately. LDAPS checks
the server name and its certificate using the ESP certificate bundle, or the
configured `ca_certificate` PEM. Plain TCP is an explicit configuration choice;
Simple Bind requires a protected network or TLS to keep credentials confidential.
StartTLS and SASL are not implemented.

For a shared SIP account, use `account_id: ha` instead of explicit credentials.
The directory reads an owned snapshot from the existing registration owner and
refreshes after its configuration revision changes. Temporary registration loss
keeps the last directory; removing the account clears only this provider's rows.
No credentials are logged or exposed through update/error triggers.

Managed HA mode uses `managed_by_ha: true`, `account_id: ha`, `api_actions: true`,
`api.custom_services: true` and `voip_stack.ha_integration.auto_register: true`.
The real native actions are:

- `configure_directory(server, port, base_dn, bind_dn, account_id, tls, enabled)`
- `refresh_ldap_directory()`

Managed mode starts disabled until HA supplies configuration. LDAP is the sole
dynamic provider. Identical configuration is idempotent. For a directory
change with identical configuration, call `refresh_ldap_directory`; periodic
refresh defaults to five minutes. Standalone API configuration is optional and
uses `configure_ldap_directory` plus `configure_ldap_credentials` only with
explicit external credentials. YAML automation can call `ldap_directory.refresh`.

A successful search is staged off the main loop and published atomically after
its terminal result. The worker streams at most 256 entries and retains a
deterministic prefix, bounded by `max_entries`
(default 64). The canonical phonebook has 64 total slots, including manual
contacts, which take precedence. Excess directory rows are omitted whole;
identity and SIP routes are never shortened to fit.

Terminal `sizeLimitExceeded` with received rows is a usable bounded result.
Status is `truncated` when the server or local capacity limited the directory,
and `ready` otherwise. Both use the normal refresh interval. `omitted_count()`
counts known local omissions; `search_limited()` also identifies the server
limit, whose unknown remaining count cannot be inferred. `on_truncated` receives
the known omitted count. Narrow the directory filter or reduce manual contacts
when all required entries do not fit.

Malformed/truncated frames, wrong message IDs, too many wire entries, timeout,
authentication failure and other unsuccessful terminal results retain the
previous snapshot. Valid rows alongside invalid rows are published together;
`discarded_count()` and `on_invalid_records` report the discarded count. Warnings
and those triggers are emitted once per generation or changed result counts.
If every contact is invalid, the previous directory remains and the refresh
reports an error. An empty successful result clears this provider. Selection
follows stable identity across caption changes.

Standard attributes are `uid` for identity, `displayName` or `cn`,
`telephoneNumber`, `labeledURI` and `ou`. Phone records use the literal SIP
username as `uid`, at most 64 UTF-8 bytes. Other records retain their public
route identity, at most 1024 UTF-8 bytes; a missing `uid` uses the actual URI
user or number. No UUID or DN hash is generated. SIP URI authority and transport
remain independent of the display number. Captions use up to 64 UTF-8 bytes
with safe shortening, DNS hosts up to 253 bytes, and complete encoded SIP routes
up to 2048 bytes. Identity and routing text are never silently shortened.
An escaped username such as `Caff%C3%A8%20%40Casa` represents the literal
user `Caffè @Casa`. Two contacts can share a display name and still have
different IDs and SIP addresses.

Display kind and number are available even without LDAP or BLF; stable identity
falls back to the existing route. The UI reads the same phonebook and calls the
existing call owner through `get_contact(index)` and `call_contact(stable_id)`.
The old transport-row audio hints are still validated and discarded, never
displayed as a number. Stable IDs, provider and account storage remain gated.
Contact metadata is shared with BLF: managed HA resources
use their declared kind; ordinary external LDAP contacts may opt into automatic
watching as `CONTACT`. Groups, services and automations are excluded by BLF's
existing policy. LDAP itself starts no subscription lifecycle.

### Optional contact photos and categories

Add `contact_photos: true` to your existing `ldap_directory` configuration
to let a display use contact photos and filter the phonebook by category.
The option works with an external LDAP server or a managed directory.

Each directory contact then keeps a photo link and its categories. The photo
link is the first `http://` or `https://` value of `labeledURI` whose label is
exactly `photo` ([RFC 2079](https://www.rfc-editor.org/rfc/rfc2079)), at most
512 bytes of visible ASCII. The `photo` label is a directory convention.
The client also requests `businessCategory` and reads up to 16 values,
each at most 64 UTF-8 bytes and together at most 256 bytes including newline
separators. Excess categories are skipped whole. The normal LDAP frame
and attribute limits still apply.

A new photo link or category counts as a phonebook change. Firmware reads
`photo_url` and `categories` from `get_contact(index)`.
`contact_has_category(*contact, "Kids")` matches one category exactly,
including case. VoIP Stack stores the link. The display application handles
any image requests and decoding. The option defaults to off, which excludes
the media fields, parser and additional attribute request from the build.
Enabling it adds three text fields per slot, even for contacts without a photo.
On the 64-bit host test with ordinary strings, a slot grows from 216 to 312
bytes before any additional text allocations. ESP memory use depends on the
target ABI and signaling storage settings.

With the same option, call `get_active_peer_contact()` from the main loop in
`on_ringing`, `on_in_call`, `on_peer_changed` or `on_phonebook_update`.
The result follows the current SIP dialog, including a transfer. The lookup
checks the account and SIP address first. For external callers, the original
domain may differ from the directory server's domain. A unique, exact
`telephoneNumber` match on a contact can identify that caller. Leading zeros
and a leading plus sign matter. Up to 256 bytes of additional numbers are
retained for matching, including newline separators. The first number stays
in `number` and dialing still uses the original route.

The lookup ignores display names and leaves the selected destination alone.
An idle phone, an unknown caller or an ambiguous match returns `nullptr`.
Copy any needed values before the phonebook can change. A matched contact
can have an empty `photo_url`.

### Resource limits

- One permanent notification-driven worker, one connection and one mutex for
  configuration/results. Descriptor cancellation adds one short descriptor
  lease mutex; only the worker destroys TLS and closes its connection.
- Default worker stack 8192 bytes, priority 2, no affinity. Stack placement is
  internal by default; optional PSRAM stack follows the IDF configuration.
- Default receive buffer 8192 bytes (configurable 1024..65536), at most 256 streamed
  results per search and up to 64 staged
  contacts. Buffers prefer PSRAM by default with internal fallback.
- The canonical phonebook shares its 64 slots across all sources. With signaling
  PSRAM enabled its records and retained text use that placement and slots are
  reserved at setup. Staged records are moved into the canonical owner.
- Historical host ABI measurements before this consolidation: ContactEntry 216 bytes with ordinary strings, 264 bytes
  with the signaling wrapper. At 64 rows the stage is 13824 or 16896 host bytes;
  these are not ESP ABI or physical RAM measurements. Warm identical and changed
  nine-row provider commits make zero additional allocations in the host gate.
- Network work stays on the worker. The main loop commits at most 64 rows, then
  publishes existing phonebook callbacks. TLS connection steps have a 25 ms wait
  slice within the overall connection deadline; idle workers do no polling.
  DNS resolution remains the platform resolver's blocking contract.

Host checks cover independent LDAP BER encoding, a real ldaptor server, real
TCP/TLS peers through an OpenSSL implementation of the public ESP-TLS interface,
atomic ownership and failure cleanup under sanitizers. They do not qualify the
Espressif TLS backend, target stack high-water, flash, CPU or physical devices.

Protocol references: [RFC 4511](https://www.rfc-editor.org/rfc/rfc4511),
[RFC 4513](https://www.rfc-editor.org/rfc/rfc4513),
[RFC 2696](https://www.rfc-editor.org/rfc/rfc2696) and
[ESP-TLS](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32/api-reference/protocols/esp_tls.html).

## Quick dial and browsing on a managed display

Select quick dials for each SIP account in Home Assistant. For example, put
Reception first on the office line and the front door first on the home line.
The phone keeps one active list. Changing managed lines on the same PBX clears
the previous account's directory entries before the next LDAP bind. If that
bind fails, the previous line's entries stay hidden. Local contacts remain
available. Returning to direct dialing restores the primary HA directory.

The managed quick dial search requests the optional `voipQuickDialPosition`
attribute. Positions 1 through 64 take priority in the existing staging buffer
and in the phonebook. The server may reserve space for local contacts. If the
phone has a smaller limit, the first available positions take priority.
Without the attribute the phone retains entries by public identity and keeps
the existing display order. A successful empty list removes only this
provider's entries. External LDAP servers keep their existing search.

Two selected external contacts can share a number when their public IDs and
positions differ. Select them by ID and account. A shared SIP address alone
cannot identify either person. Only SIP accounts qualify for automatic BLF
in the managed directory. An external contact stays a contact even when
its only address is a SIP URI.

Set `browse: true` in a managed `ldap_directory` to enable the display
browser. Use `on_browse_change` to refresh the list on the main loop.
The default is off. Display packages can use `browse: auto` to enable it
only when Home Assistant manages the LDAP connection. External providers
keep the existing local list and their own directory configuration.
An old page cannot be used after switching accounts.

The display uses `browse_open()`, `browse_next()`, `browse_previous()` and
`browse_close()`. While browsing, read `browse_count()` and
`browse_contact(index)` on the main loop. Copy the stable ID and
`browse_scope()` into the row and pass both to `browse_call(id, scope)`.
For a person with multiple destinations (`choice_count(index) > 1`),
show `choice(index, option)` for each zero-based option and pass the
selected option to `browse_call(id, scope, option)`. A missing or invalid
selection cannot start a call to a multi-destination entry.
A pointer or view must never outlive a page change. Use `browse_busy()`
and `browse_error()` for status.

Only the full directory asks the managed server for `voipSipAccount`
(percent-encoded username and optional extension), `voipNumberLabel`
(label and number) and `voipPreferredNumber` (one visible labeled number).
For a grouped entry, `preferred_choice(index)` returns its zero-based option
or `SIZE_MAX` if absent, hidden or ambiguous. A tap calls the starred number
when available. Otherwise it opens the picker. Hold the row to choose any
destination. The display lists accounts first and dials by username.
The extension is for display. Next, Previous and Call navigate the open
directory and its number picker. Favorites still dial directly.
The client stores up to 1024 bytes of choice text per grouped record
for the current page. Single destinations use the existing route.

The client uses the existing LDAP worker and stage with RFC 2696 simple
paged results on the managed account directory. Each page contains at
most 32 records, further limited by `max_entries`. Next reuses the active
connection and cursor. Going back opens a new search and replays earlier
pages without retaining them. The browser closes after 45 seconds without
navigation, on a call, or when the directory is refreshed. Paging must
be supported by the server. An error leaves the quick dial book intact.
Closing a page restores the remaining quick dial refresh interval. An
interrupted or overdue refresh resumes immediately.
