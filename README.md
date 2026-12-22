# ESPHome VoIP Stack

**Turn your ESP32 into a standard SIP VoIP phone, with an optional camera and
video display. Call another ESP directly, register with a SIP PBX, or use
VoIP Stack for Home Assistant as your PBX. Home Assistant is optional.**

Use the device's microphone and speaker for two-way calls, a door phone, a
paging speaker or a listening endpoint. Add video only when the hardware and
selected camera/renderer support it. The same firmware can also run Voice
Assistant, Micro Wake Word and music playback through ESPHome's audio interfaces.

![A cutaway ESP32 phone shows VoIP Stack connecting a microphone, speaker and optional video. N-IA-Hane says "I call, therefore I am" in Zalgo to Raven, who replies "I hear you. Unfortunately."; separate RTP audio paths carry their conversation in both directions. The diagram shows direct ESP-to-ESP calling or an optional SIP PBX, with BLF, multiple accounts and coexisting Assist, wake word and music.](docs/images/voip-stack-overview.png)

*Developed and maintained by n-IA-hane, with community contributions and support. [❤️ Sponsor the project](https://github.com/sponsors/n-IA-hane)*

**Works with the default official ESPHome audio components.** Audio Stack is
**recommended for shared audio hardware and optional AEC/AFE**, but is not
required for SIP calls. VoIP Stack uses ordinary `microphone` and `speaker`
interfaces; it does not replace ESPHome's audio, mixer, resampler, media player,
Voice Assistant, Micro Wake Word or OTA components.

[Releases](https://github.com/n-IA-hane/esphome-voip-stack/releases)
| [Stable release 2026.12.1](CHANGELOG.md#2026121)
| [Changelog](CHANGELOG.md)
| [Upgrade steps](#codec-schema-migration)

VoIP Stack 2026.12.1 requires ESPHome **2026.12.0 or newer** and ESP-IDF. The Audio Stack
AEC example below also requires a supported S3/P4 and PSRAM.
Choose microphone, amplifier, codec and display pins for your actual board.

## Choose your calling path

| You want to | Use | Home Assistant required? |
| --- | --- | --- |
| Call between two ESPs on the LAN, like a hands-free walkie-talkie | Static contacts and direct SIP | No |
| Make the ESP an extension of your existing phone system | One or more SIP registration accounts | No |
| Share accounts, routing, a directory and HA cards or automations | [VoIP Stack for Home Assistant](https://github.com/n-IA-hane/esphome-intercom) as the SIP PBX | Yes, for those HA features |
| Add calls to an Assist or music device | Existing audio endpoints, optionally Audio Stack with AEC/AFE | Only if the selected application needs it |

Start with [official ESPHome audio](#standalone-native-esphome-audio) or the
[Audio Stack + AEC example](#audio-stack-with-echo-cancellation-aec), then choose
[PBX registration](#register-with-a-sip-pbx) or
[direct ESP-to-ESP calling](#direct-esp-to-esp-calls). For a complete supported
board configuration, use the [maintained device profiles](https://github.com/n-IA-hane/esphome-intercom/tree/main/yamls)
and keep that board's wiring and audio backend.

## Register with a SIP PBX

The ESP is the SIP phone. Your PBX supplies its account and routes calls to
extensions, groups or external numbers. The PBX can be VoIP Stack for Home
Assistant or another compatible SIP system. No HA adapter is needed for an
external PBX.

Merge this fragment into the **one** `voip_stack` block that already declares
your microphone/speaker and `audio.codecs`. Use credentials and a registrar
from your PBX. This is connection configuration, not a complete board YAML.

```yaml
voip_stack:
  id: phone
  ha_integration: false
  registration:
    default_line: office
    accounts:
      - account_id: office
        registrar: pbx.example.org
        username: "101"
        password: !secret office_sip_password
        transport: tcp

button:
  - platform: template
    name: Call reception
    on_press:
      - voip_stack.start_call_on_line:
          id: phone
          line: office
          target: "102"
```

A successful registration lets the PBX call extension `101`; the button calls
`102` through the same account. Answer or hang up with your existing phone
controls or the `voip_stack.answer_call` and `voip_stack.stop` actions.
UDP and TCP signaling are supported; RTP audio/video still use UDP. Select
codecs that both the ESP and PBX support. [PCM, G.722 and Opus](#codec-profiles-and-media-route)
have different hardware and format limits.

### Two accounts on one phone

Using VoIP Stack for Home Assistant? Keep the first assignment and add the
same ESP under **Physical phones** on the second SIP account. On a display
with the shared Options menu, open **SIP accounts** and tap **Set as default**
to choose the outgoing line. The handset remembers the choice after restart.

For two manual registrations, replace the previous `registration` block with
this one. `account_id` is the local line name used by actions; it need not
match the SIP username. The default pool holds two accounts and can be set to
at most four. The phone still handles one conversation at a time.

```yaml
voip_stack:
  registration:
    max_accounts: 2
    default_line: office
    accounts:
      - account_id: office
        registrar: pbx.example.org
        username: "101"
        password: !secret office_sip_password
        transport: tcp
      - account_id: workshop
        registrar: 192.0.2.20
        username: "201"
        password: !secret workshop_sip_password
        transport: udp
```

Use `line: workshop` in `voip_stack.start_call_on_line` for an individual call,
or `voip_stack.select_line` for subsequent calls. Selecting another line does
not move an active conversation. Optional HA auto-enrollment can coexist with
manual PBX accounts; its managed `ha` account consumes one slot in the same
pool. See the [registration reference](esphome/components/voip_stack/REGISTRATION.md)
for authentication, provisioning and saved account overrides.

## BLF, presence and mailbox status

A supporting PBX can publish whether another extension is ringing or busy
through standard **BLF** (`dialog` subscriptions), and optional online presence
through the SIP `presence` package. These are server-provided observations;
a direct static contact alone does not provide BLF.

For example, extend an existing `office` registration with this fragment.
`192.0.2.10` represents the PBX address: replace it with your actual PBX IP.
The contact's route `102` and `account_id` keep dialing and monitoring on the
same registered line.

```yaml
voip_stack:
  blf:
    account_id: office
    watch_contacts: true
    presence: true
    max_subscriptions: 16
  static_contacts:
    - name: Reception
      ip: 192.0.2.10
      route: "102"
      contact_id: reception-102
      kind: sip_account
      account_id: office
  on_blf_state:
    then:
      - lambda: |-
          ESP_LOGI("phone_status", "%s on %s: %s, available=%s",
                   contact_id.c_str(), account_id.c_str(), state.c_str(),
                   available ? "true" : "false");
```

Use `get_contact_blf(contact_id, account_id)` from your display code to show
that same state, or react to `on_blf_state` in an ESPHome automation. The PBX
must authorize and support the relevant subscriptions. An unavailable or
expired subscription is not proof that the remote phone is idle. Leave BLF
out on a device that has no use for remote extension state.

Optional `registration.message_waiting: true` enables per-account voicemail
message counts. It requires PBX support for `message-summary`; listening to
messages is an ordinary SIP call, not a recording downloaded by MWI.
The [LDAP directory](docs/LDAP_DIRECTORY.md) can populate contacts and their
monitoring metadata without hard-coding every extension.

## One VoIP stack per ESP

The component currently supports one `voip_stack` instance per ESP firmware.
Its switches, numbers, buttons, text entities and text sensors resolve that
instance automatically, so examples omit the optional `voip_stack_id` field.
Keep the stack's explicit `id`, such as `phone`, when actions or lambdas refer
to it. Microphone and speaker IDs still select the actual audio endpoints and
must be kept where needed.

## What this is

VoIP Stack supplies SIP call control, SDP capability negotiation and RTP media.
The microphone/speaker components continue to own the hardware; one phone
runtime owns signaling, media negotiation, contacts and call cleanup.

```text
   ESPHome microphone / microphone_source        ESPHome speaker
   (native i2s_audio, esp_audio_stack,           (native i2s_audio,
    any processed source)                         esp_audio_stack, mixer...)
                 \                                   /
                  \                                 /
                   +--------- voip_stack ----------+
                   |  SIP signaling (UDP or TCP)   |
                   |  SDP offer/answer             |
                   |  RTP media (always UDP)       |
                   |  jitter buffer                |
                   |  call finite-state machine    |
                   |  phonebook / dial plan        |
                   |  diagnostic snapshots         |
                   +-------------------------------+
                     |            |            |
                 triggers      actions      entities
```

Two scope decisions shape the component:

**Audio hardware and echo cancellation stay with their audio components.** It consumes microphone and speaker interfaces. When software AEC/AFE is needed, [`esp_audio_stack`](https://github.com/n-IA-hane/esphome-audio-stack) owns the audio graph and hands `voip_stack` a clean post-processor microphone. Legacy processing options on `voip_stack` are intentionally gone.

**Direct SIP and optional PBX accounts.** Two ESPs can call directly without a
server. Registered calls use the selected PBX account and that PBX's routing.
VoIP Stack for Home Assistant is one optional PBX and management integration.

## What it gives you

**A real SIP endpoint.** INVITE/ACK/BYE over UDP or TCP signaling, SDP offer/answer, RTP media that stays UDP in both signaling modes, and a jitter buffer on the receive path.

**Three supported media roles, inferred from YAML.**

| YAML wiring | Published mode | Runtime behavior |
|---|---|---|
| microphone + speaker | `full_duplex` | Sends mic audio, plays remote audio. |
| microphone only | `mic_only` | Sends mic audio; incoming audio is ignored. |
| speaker only | `speaker_only` | Plays incoming audio; no TX task is created. |

Mic-only and speaker-only are not degraded modes. They exist for paging speakers, monitor devices, split installations, and hardware that physically has one direction.

**Explicit per-direction PCM negotiation.** TX and RX formats are declared independently: sample rate from 8000 to 48000 Hz, RTP-mappable PCM format `s16le`/`s24le`/`s24le_in_s32`, 1 or 2 channels, packet time 10/16/20/32 ms. Devices advertise their declared media capabilities.

**Explicit codec declarations.** `audio.codecs` declares each supported codec and its ordered TX/RX formats. Validation checks those PCM boundaries against the microphone and speaker. Maintained packages supply the declarations, so their defaults need no user edits.

**Local contacts and optional shared directories.** Static contacts work without
a server. LDAP can supply a PBX directory. Contacts choose outbound routes;
incoming calls use the selected registered account or an explicit direct-call
opt-in, independently of whether that caller appears in the phonebook.

**Self-describing devices.** The component publishes text sensors for state, transport, destination, caller, contacts, SIP snapshot and last terminal reason.

**Honest failure taxonomy.** The FSM distinguishes `BUSY`, `DECLINED`, `CANCELLED`, `MEDIA_INCOMPATIBLE`, `TRANSPORT_UNREACHABLE` and `AUTH_REQUIRED_UNSUPPORTED`.

**Compile-time pruning.** A speaker-only build contains no VoIP TX path and a mic-only build contains no RX-to-speaker path.

**Optional video.** Native ESP32-S3 cameras can transmit JPEG during calls. Supported S3 LVGL displays can receive JPEG through the separate `esp_video_renderer` sink adapter. Camera and receive-display roles are independent; S3 does not decode H.264. ESP32-P4 adapters support camera transmission and remote-video decode/display. JPEG and H.264 remain separate compile-time profiles. The camera component owns capture and borrowed frames, the codec-specific source owns encoding or compressed-frame forwarding, and `p4_video_renderer` owns receive decode and panel presentation. Audio-only builds do not include these components or their codec dependencies.

**Full ESPHome automation surface.** Triggers, actions and conditions are normal ESPHome automations.


For a display sink, load the renderer repository and reference the existing
renderer ID. Native creates the transport adapter automatically:

```yaml
external_components:
  - source: github://n-IA-hane/esphome-video-renderer@main
    components: [video_renderer, esp_video_renderer]  # or p4_video_renderer
# Keep the normal renderer/display/LVGL declarations.
voip_stack:
  video:
    codec: jpeg
    sink: incoming_video
```

The P4 renderer component has moved to `esphome-video-renderer`; its renderer ID
and `attach_video_container` hook are unchanged. For S3 custom configurations,
remove the old nested renderer `voip:` block and use the renderer ID instead of
the old sink ID. See the [renderer migration guide](https://github.com/n-IA-hane/esphome-video-renderer/blob/main/docs/MIGRATION_RENDERER_OWNERSHIP.md).

H.264 source-only configurations also load the renderer repository's
`video_renderer` component as a normal build dependency. This common component
provides the pinned H.264 codec dependency, not a renderer instance, LVGL object
or task. Declare `components: [video_renderer]` in that external source when no
display renderer is configured. Audio-only builds do not load it.

## Scenarios

| Goal | Shape |
|---|---|
| Two ESP intercoms calling each other on a LAN, no server | `voip_stack` + static contacts, direct SIP/UDP |
| Doorbell that rings phones and HA dashboards | `voip_stack` + the HA integration from `esphome-intercom` |
| Voice assistant device that is also an intercom | `esp_audio_stack` + `voip_stack` |
| Paging speaker in a workshop | speaker-only `voip_stack` |
| Baby monitor / listen-in device | mic-only `voip_stack` |
| PBX/provider trunk reaching ESP devices | HA terminates the trunk and routes; ESPs stay plain SIP peers |
| Offline installation with a fixed dial plan | `static_contacts`, no HA required |

## Core concepts

**Endpoint.** A SIP phone identified by its account username and standard SIP address. REGISTER and Contact establish its signaling route; SDP describes its media capabilities. Diagnostic entities do not negotiate calls.

**Capability mode.** Derived from wiring. It gates task creation at runtime and code inclusion at compile time.

**Phonebook.** The outbound dial plan: an ordered list of contacts the device can call, navigated by `next_contact`/`prev_contact` or addressed by name. Sources are static YAML contacts, runtime actions, and LDAP.

**Audio format contract.** Each codec's `tx` list describes what the device sends, and its `rx` list what it accepts. Packet times are independent. Missing codec declarations are configuration errors.

**Call FSM.** One explicit state machine drives the lifecycle. Every state is observable through the `state` text sensor, triggers and conditions. Terminal outcomes are published through `last_reason`.

## Installation

```yaml
external_components:
  - source: github://n-IA-hane/esphome-voip-stack@main
    components: [voip_stack]
```

Build this example with ESPHome 2026.12.0 or newer.

Requirements: ESP-IDF framework. PSRAM is recommended for full-duplex profiles and required by co-resident AEC/AFE processing. RTP media requires UDP reachability between peers in both signaling modes.

When pairing with the audio stack, pull both:

```yaml
external_components:
  - source: github://n-IA-hane/esphome-audio-stack@main
    components: [esp_audio_stack, esp_aec]
  - source: github://n-IA-hane/esphome-voip-stack@main
    components: [voip_stack]
```

### Codec schema migration

Custom configurations now declare `audio.codecs` explicitly. Move their primary
formats and alternatives into each codec's ordered `tx` and `rx` lists. The old
`audio.tx/rx` and `tx_formats/rx_formats` syntax is rejected. Maintained packages
already supply the declarations. Follow the
[migration guide](https://github.com/n-IA-hane/esphome-intercom/blob/main/docs/ESP_AUDIO_CODECS.md#migrate-an-existing-custom-yaml).

### Earlier upgrades from 2026.10.1

- Update the builder to **ESPHome 2026.12.0 or newer**, then rebuild and upload.
- If custom S3 VoIP-only YAML supplies multiple Opus formats, keep their decoded PCM sample
  rate, sample format and channel count identical within each direction. When
  Opus is declared for RX, all receive formats must share its decoded PCM
  geometry. Packet times may differ. This Opus restriction does not apply to
  mixed PCM/G.722 receive-rate conversion without Opus.
- With native HA integration enabled, remove manually declared API actions
  named `start_call_on_line` or `hangup_call_if_id`; the component provides them.
  Existing `start_call`, answer and hangup action names remain valid.

Microphone-only and speaker-only configurations now advertise their actual SDP
direction. Settings for absent audio hardware remain accepted and are ignored.
The older migration from copied HA packages to native discovery already shipped
in 2026.10.0; it is not another required migration for an up-to-date 2026.10.1 YAML.

### Add a custom ESP phone to Home Assistant

With ESPHome 2026.12.0 or newer, `voip_stack` provides discovery entities,
call-control actions and HA phonebook reception directly. No VoIP HA package
is needed. Enable native service registration alongside any API encryption:

```yaml
api:
  custom_services: true
```

A package that runs inside a host firmware with its own API can instead
request native action support with `voip_stack.ha_integration.compile_custom_services: true`.
This opt-in compiles VoIP actions on the existing ESPHome API. The host
keeps its encryption settings and actions. An explicit `api.custom_services: false`
still blocks this configuration.

Keep your microphone and/or speaker configuration. The component works with
native ESPHome audio as well as Audio Stack. HA integration is enabled when
API is configured; use `voip_stack.ha_integration: false` for standalone SIP.
The selected SIP line owns routing. `initial_contact` selects only the initial
destination; an empty value selects the first alphabetical phonebook entry.

Automatic discovery exposes the short **VoIP State** entity. SIP Contact and SDP
provide routing and media capabilities. The retired `endpoint` text sensor must
be removed from custom YAML, followed by an ESP firmware rebuild. Update the HA
integration and rebuild ESP firmware together; old JSON roster commands and
private media descriptors have no replacement API.

Managed SIP registration with Home Assistant is optional:

```yaml
voip_stack:
  ha_integration:
    auto_register: true
```

Home Assistant sends the first account as `ha` over the existing ESPHome API.
Add the same phone on another SIP account to register an additional line.
The default firmware has two slots. Set `registration.max_accounts` to 3 or 4
for a larger handset. A manual PBX account occupies a slot too.

The `get_sip_accounts` action reports the available capacity and the configured
lines. Each line shows its SIP username, registrar, connection state and
outgoing selection. A selection made on the display survives a restart.
Use `start_call_on_line` to choose another line for just one call.

Identical provisioning keeps the current binding and call. Changes wait for the
current call and the old registration transaction before applying the latest
configuration through the existing registration owner. The HA display name
changes the outgoing caller name while preserving the device's routing identity.
Disconnecting the native API does not remove the SIP account.

Omitting `auto_register`, or setting it to `false`, preserves direct/phonebook
behavior and optional manual PBX registration. Without a `registration` section,
the registration engine and its saved-account pool are compiled out. Managed
registration adds no audio worker, media buffer or dependency on LDAP, BLF or an
ESP mailbox client.

### Incoming caller pictures

On a phone with a display, add `caller_images: true` to the existing
`voip_stack` block to let the display use a picture link supplied by the PBX
with the incoming call. This works without LDAP. The display application
decides which images to fetch and draw. See [caller image delivery](esphome/components/voip_stack/README.md#caller-image-delivery)
for the registration requirements, display hooks and URL checks.

### What you hear when calling

You hear a ringing tone when the other phone actually rings (SIP 180).
If the network plays a recorded announcement first, the phone plays that
audio instead. A redirect (181), a place in a queue (182) or progress (183)
alone keeps the call in the calling state. A busy phone (486 or 600) and
an unavailable service (503) have distinct short tones. Hanging up stops
the sound. Incoming ringtones have their own settings below.

For Italian tones, add these options to the existing phone configuration.

```yaml
voip_stack:
  tone_country: IT
  on_call_progress:
    - lambda: |-
        if (code == 182) ESP_LOGI("phone", "Waiting in the queue");
```

With a speaker, the default is `ITU`. Choose `AT`, `AU`, `BR`, `CA`, `CH`,
`CZ`, `DE`, `ES`, `FR`, `GB`, `IT`, `NL`, `PT`, `SA` or `US` for a national
tone plan. Use `"OFF"` to remove local progress tones from the build.
Country settings follow the [ITU national tone plans](https://www.itu.int/dms_pub/itu-t/opb/sp/T-SP-OB.955-2010-OAS-R1-PDF-E.pdf).
They do not change the signaling or the incoming ringtone.

Before answer the phone can listen to one early stream announced with
compatible SDP in a 180 or 183. All offered receive formats must share a
speaker output format. Early playback does not transmit microphone audio
or start video. The final answer selects the media for the call.

### Distinctive ringtones

Give the front door and the office different sounds. In a VoIP Stack phone
profile with a local ringtone, add your clips under `audio_file` and map the
SIP keys from your PBX to their IDs. Keep the existing phone configuration
and add the following settings.

```yaml
audio_file:
  - id: door_bell
    file: sounds/door.flac
  - id: office_ring
    file: sounds/office.flac

voip_stack:
  distinctive_ringtones:
    entrance: door_bell
    sales: office_ring
```

Rebuild and install the firmware after changing the map or the clips. Each
clip occupies space in flash. A compatible INVITE with
`Alert-Info: <http://127.0.0.1>;info=sales` selects `office_ring` for that
call. The phone matches keys without regard to case. Use 1 to 32 ASCII
letters, digits, underscores or hyphens, starting with a letter or digit.
Auto-answer, intercom and paging keys are reserved.

The same map applies to direct SIP calls if you already allow them. The
phone never fetches the URI in an INVITE. Missing, unknown or ambiguous
keys and calls with `Answer-Mode` keep the normal ringtone. This option
does not change who may call or which calls answer automatically. Omit
the map to leave the feature out of the firmware.

In your own ESPHome project, use this expression as the `media_url` of
your existing `media_player.play_media` action while the phone rings.
Replace `phone` and `default_ring` with your `voip_stack` and default
`audio_file` IDs. The player needs an `audio_file` media source.

```yaml
media_url: !lambda |-
  return id(phone).get_ringtone_url("audio-file://default_ring");
```

The getter is compiled when the map has at least one entry. Outside local
ringing it returns the default supplied by your action.

### Per-call paging answer mode

Paging uses the standard SIP `Answer-Mode` header from
[RFC 5373](https://www.rfc-editor.org/rfc/rfc5373.html). An authorized
`Answer-Mode: Auto` request can answer that call without changing the persistent
**Auto Answer** switch. A `Manual` request, including `Manual;require`, waits for
local acceptance even when that switch is on. Unknown mode tokens and extension
parameters are ignored. An unauthorized `Auto;require` request is rejected with
403; ordinary `Auto` falls back to the existing local answer policy. Busy and
Do Not Disturb checks still apply.

The managed HA account established by `ha_integration.auto_register: true`
allows paging from its matched registrar peer. Manual PBX accounts must opt in:

```yaml
voip_stack:
  registration:
    accounts:
      - account_id: office
        registrar: pbx.example.org
        username: "100"
        password: !secret pbx_password
        allow_paging_auto_answer: true
```

`registration.accounts[].allow_paging_auto_answer` defaults to `false`. The same
account field is supported by the YAML `voip_stack.set_account` action. Account
matching includes the registrar's bound signaling peer; a caller-supplied name
alone does not grant paging access.

For direct paging, allow direct SIP calls and authorize the source IPv4 addresses for paging:

```yaml
voip_stack:
  registration:
    accept_direct_calls: true
  paging_auto_answer_peers: [192.0.2.20]
```

Ordinary direct calls require manual answer. The paging list is empty by default and retains at most 16 distinct addresses. It does
not override a matched PBX account whose paging permission is disabled.
`Priv-Answer-Mode` and vendor-specific auto-answer headers do not grant paging
permission. Answer mode controls acceptance only; the negotiated SDP direction
still determines whether the microphone transmits.

For an HA action that selects an outgoing line, the native API provides
`start_call_on_line(dest, line, send_video, receive_video)`. The ESP originates the SIP INVITE and creates
its Call-ID. Home Assistant creates the PBX session when that INVITE arrives.
`hangup_call_if_id(call_id)` cancels only the actual call whose identity matches,
so a delayed command cannot hang up a later call. `start_call(dest)` retains its
ordinary phonebook behavior and configured native video intent. For an audio call,
pass both video arguments as `false`; receive-only video uses `false, true` and
requires a configured sink. Sending also respects the camera privacy setting.
The managed Home Assistant line is `ha`; `direct`
selects a direct peer. Other line names identify configured registered accounts.

Upgrading requires rebuilding and uploading the firmware together with the
maintained HA packages. Remove the old `start_call_via_ha` custom action; its
controller-supplied Call-ID contract has been retired.

See the [entity and migration guide](https://github.com/n-IA-hane/esphome-intercom/blob/main/docs/ESP_ENTITY_SURFACE.md)
for the retired packages and entity customization. Old package/action
declarations are rejected rather than silently creating duplicate controls.

The standard [LDAP directory](docs/LDAP_DIRECTORY.md) refreshes the existing
phonebook atomically, preserves manual contacts and shares contact metadata with
BLF. LDAP is the only dynamic directory provider; static contacts remain
available for offline installations.

## Audio wiring

### Standalone native ESPHome audio

The official ESPHome I2S microphone and speaker work directly. This complete
audio section uses separate RX/TX clock buses; GPIOs are examples for an S3,
not universal board pins. Keep your ESP-IDF, network and board configuration.
See the [complete native example](examples/native-full-duplex.yaml).

```yaml
i2s_audio:
  - id: rx_i2s
    i2s_bclk_pin: GPIO12
    i2s_lrclk_pin: GPIO13
  - id: tx_i2s
    i2s_bclk_pin: GPIO9
    i2s_lrclk_pin: GPIO10

microphone:
  - platform: i2s_audio
    id: native_mic
    adc_type: external
    i2s_audio_id: rx_i2s
    i2s_din_pin: GPIO11
    channel: right
    sample_rate: 48000
    bits_per_sample: 32bit

speaker:
  - platform: i2s_audio
    id: native_speaker
    dac_type: external
    i2s_audio_id: tx_i2s
    i2s_dout_pin: GPIO14
    channel: mono
    sample_rate: 48000
    bits_per_sample: 16bit

voip_stack:
  id: phone
  microphone_source:
    microphone: native_mic
    bits_per_sample: 16
    channels: [0]
  speaker: native_speaker
  audio:
    codecs:
      - codec: pcm
        tx:
          - { sample_rate: 48000, pcm_format: s16le, channels: 1, frame_ms: 10 }
        rx:
          - { sample_rate: 48000, pcm_format: s16le, channels: 1, frame_ms: 10 }
```

Use `microphone_source:` when the ESPHome microphone is wider than the VoIP
stream and `voip_stack` must select a channel or bit depth. In the example
above the I2S microphone selects a 32-bit input channel, while the SIP/RTP TX stream is
16-bit mono, so `microphone_source` selects one channel and converts the
sample width before VoIP sends it.

Use `microphone:` when the referenced microphone already exposes the exact PCM
stream you declare in the applicable `audio.codecs[].tx` list. This is the normal shape with
`esp_audio_stack`, because its microphone platform already publishes the
post-AEC/AFE clean microphone stream.

<a id="audio-stack-facade"></a>

### Audio Stack with echo cancellation (AEC)

Audio Stack is recommended when calls share hardware with Voice Assistant,
Micro Wake Word or music, especially when you need software echo reduction.
It is optional: the native ESPHome audio example above remains supported.

This complete audio section illustrates one I2S microphone and amplifier on an
S3 with PSRAM. Adapt the GPIOs and left/right microphone selection to your
board. Audio Stack owns the capture/playback bus. Its speaker output supplies
the software playback reference to AEC; `clean_mic` publishes the processed
16 kHz microphone stream to VoIP.

```yaml
external_components:
  - source: github://n-IA-hane/esphome-audio-stack@main
    components: [esp_audio_stack, esp_aec]
  - source: github://n-IA-hane/esphome-voip-stack@main
    components: [voip_stack]

esp_aec:
  id: call_aec
  sample_rate: 16000
  mode: sr_low_cost

esp_audio_stack:
  processor_id: call_aec
  sample_rate: 48000
  output_sample_rate: 16000
  bits_per_sample: 32
  slot_bit_width: 32
  rx_slot_mode: stereo
  mic_channel: left
  i2s_bclk_pin: GPIO6
  i2s_lrclk_pin: GPIO7
  i2s_din_pin: GPIO4
  i2s_dout_pin: GPIO8
  aec_reference: ring_buffer

microphone:
  - platform: esp_audio_stack
    id: clean_mic

speaker:
  - platform: esp_audio_stack
    id: stack_speaker
    sample_rate: 48000
    bits_per_sample: 16
    num_channels: 1

voip_stack:
  id: phone
  microphone: clean_mic
  speaker: stack_speaker
  audio:
    codecs:
      - codec: pcm
        tx:
          - { sample_rate: 16000, frame_ms: 20 }
          - { sample_rate: 48000, frame_ms: 10 }
        rx:
          - { sample_rate: 48000, frame_ms: 10 }
          - { sample_rate: 16000, frame_ms: 20 }
```

The 48 kHz playback and 16 kHz processed microphone are separate contracts.
The declared alternatives let ordinary SDP negotiate a compatible mapping in
both directions; VoIP's existing converters bridge the declared local rates.
AEC reduces the local speaker's echo in microphone capture. Reference routing,
levels, placement and the finished device still determine the audible result.

Voice Assistant and Micro Wake Word can consume that same processed microphone.
Use ESPHome's mixer/resampler components when several playback sources share
the output. Your runtime configuration decides when Assist sessions, wake-word
listening, music and calls run; adding VoIP does not replace those applications.

For full configurations and hardware alternatives, see the
[Audio Stack AEC example](https://github.com/n-IA-hane/esphome-audio-stack/blob/main/examples/02-esp-audio-stack-aec.yaml),
[codec-free dual-microphone example](https://github.com/n-IA-hane/esphome-audio-stack/blob/main/examples/05-stereo-i2s-downmix.yaml)
and [audio setup guide](https://github.com/n-IA-hane/esphome-audio-stack#choose-a-complete-device-or-a-custom-audio-path).
For the full speech front end, use `esp_afe` instead of `esp_aec` and point the
same `esp_audio_stack.processor_id` at it; see the
[complete AFE example](https://github.com/n-IA-hane/esphome-audio-stack/blob/main/examples/03-esp-audio-stack-afe.yaml).
No AEC/AFE processing fields belong inside `voip_stack`.

### Microphone-only and speaker-only

```yaml
# Paging speaker
voip_stack:
  id: pager
  speaker: local_speaker

# Listen-in device
voip_stack:
  id: monitor
  microphone: processed_mic
```

## Audio format negotiation

Per-direction format blocks accept `auto` per field or as the whole block:

| Field | Values | Default |
|---|---|---|
| `sample_rate` | Codec-supported local PCM rate | required |
| `pcm_format` | `s16le`, `s24le`, `s24le_in_s32` for applicable PCM profiles | `s16le` |
| `channels` | Codec-supported channel count | `1` |
| `frame_ms` | PCM 10/16/20/32; G.722 and Opus 10/20 | required |

`audio.codecs` is required and contains one object per declared codec. Each
object has ordered `tx` and `rx` format lists. `sample_rate` and `frame_ms` are
explicit; `pcm_format` defaults to `s16le`, and `channels` to 1. Up to eight
formats are allowed per direction across all codecs. Only declared codecs and formats are enabled.
The old `audio.tx/rx` and `tx_formats/rx_formats` syntax is rejected with
migration instructions.

Transmit and receive packetization are negotiated independently. Local SDP
`ptime` describes our receive preference; the remote value guides transmission.
The remote `maxptime` bounds transmission to declared formats within that limit.
The maintained FULL packages prefer PCM TX at 16 kHz/20 ms and RX at 48 kHz/10 ms,
with explicit compatible alternatives. RX at 16 kHz must not displace the
preferred 48 kHz HA-to-ESP stream when it is supported.

Standard SDP lists every accepted mapping without private per-payload direction
attributes. Sendrecv mappings must be usable in both directions. A native
16 kHz microphone can transmit a declared 48 kHz fallback through the shared
streaming PCM converter, prepared at setup and run in the existing TX task.
Only profiles declaring rate conversion compile that transmit adapter.

The default outgoing payload budget remains 1200 bytes. Receive storage is
independent: a 2048-byte RTP datagram buffer and 2048-byte decoded PCM buffer
admit mono L16 48 kHz/20 ms packets (1920 payload bytes). The maintained PCM
receiver prefers 48 kHz/10 ms and advertises a truthful shared `maxptime:20`.
The RTP task uses 448 additional stack bytes for the larger datagram buffer;
configured receive/jitter storage follows the largest declared frame. CPU and
combined internal/PSRAM budgets require representative firmware qualification.

See the [codec and migration guide](https://github.com/n-IA-hane/esphome-intercom/blob/main/docs/ESP_AUDIO_CODECS.md)
for complete PCM, G.722 and Opus examples and the distinction between local
PCM rate and RTP clock rate.

For a conventional PBX account, use optional SIP REGISTER. PCM remains the
default; declare G.722 alongside it when the PBX permits that codec. See the
[registration guide](https://github.com/n-IA-hane/esphome-intercom/blob/main/docs/ESP_REGISTRATION.md)
for accounts and the
[classic PBX guide](https://github.com/n-IA-hane/esphome-intercom/blob/main/docs/CLASSIC_PBX.md)
for the separate legacy static L16 examples.

RTP packet sizes are guarded by `udp_max_payload` (default 1200 bytes), enforced at validation.

## Transport

SIP is the only call-control protocol. `transport` selects the SIP signaling transport; RTP media remains UDP in both modes:

```yaml
voip_stack:
  id: phone
  transport: tcp        # or udp
  sip_port: 5060
  rtp_port: 40000
```

TCP signaling is useful where UDP SIP is filtered or unreliable; per-contact
`transport` allows mixing.

SIP/UDP also requires IPv4 reassembly when a peer's request exceeds the link
MTU. The component enables `CONFIG_LWIP_IP4_REASSEMBLY` in ESP-IDF builds for
both direct and registered calls. Without it, a fragmented INVITE can be
discarded before the SIP parser even though REGISTER succeeds. Rebuild the
firmware to apply this SDK configuration.

Reassembly retains ESP-IDF's bounded default pool, with 10 pending pbufs in
[ESP-IDF 5.5.6](https://github.com/espressif/esp-idf/blob/v5.5.6/components/lwip/Kconfig).
This does not increase the 2047-byte SIP/UDP receive limit or enable IPv6
reassembly. Larger messages still require an appropriate transport and message
size; see [RFC 3261 section 18.1.1](https://www.rfc-editor.org/rfc/rfc3261.html#section-18.1.1).

### DTMF duration limits on ESP

The firmware `send_dtmf` action uses the negotiated RFC 4733 clock. A request
must be at least 40 ms and at most 8000 ms, and fit the event's 16-bit duration
field. Consequently the accepted maximum is 8000 ms at 8 kHz, 4095 ms at
16 kHz, or 1365 ms at 48 kHz. The firmware does not segment a longer press;
`send_dtmf()` returns false before queuing any digit. `can_send_dtmf()` describes
current call readiness and queue capacity, not support for every duration.
HA's own DTMF relay behavior does not extend this firmware API contract.

## Native media discovery and keepalive

An OPTIONS request can read the configured audio capabilities without opening a
call or acquiring audio hardware. The SDP uses audio port zero and advertises
the configured codecs and directions. It includes a packet-time hint only when
all described directions support that value. A busy endpoint replies 486 to an
out-of-dialog request; a matching in-dialog request replies 200 and preserves
the call.

Registered accounts query peer capabilities after a new binding. Discovery is
advisory: calls can start immediately with ordinary SDP, including when OPTIONS
is rejected or unanswered. Directional-audio support comes from the peer's SDP,
and expires with the binding. It is never inferred from an account or device
name. The INVITE answer remains authoritative for rates, payloads and framing.

`registration.keepalive_interval` defaults to `15s`; `0` disables periodic
OPTIONS. Each ping reuses the registered UDP socket or TCP flow and does not
renew the binding or use Digest credentials. A matching final reply, including
401 or 405, proves the signaling flow answered. A timeout or changed observed
mapping starts a REGISTER refresh. This is ordinary SIP OPTIONS reachability,
without RFC 5626 outbound negotiation or an RTP NAT keepalive guarantee.

Before sending an original INVITE, the endpoint binds its advertised audio RTP
port. Final media preparation adopts that socket, retaining packets received
before the answer. Cancellation, rejection and timeout release it through the
existing media cleanup barrier. Decoders and audio devices still start only
after negotiation. Packet times and alternatives come from the declared codec
lists. Maintained FULL packages prefer 16 kHz/20 ms TX and 48 kHz/10 ms RX.

## Blind audio call transfer

An established audio call over UDP or TCP can receive a blind SIP REFER from a PBX
or another SIP phone. The ESP calls the supplied IPv4 SIP destination and
reports the outcome with NOTIFY (`message/sipfrag`). The existing conversation
continues while the destination rings. A rejection or failed attempt leaves
that conversation available; a successful answer switches to the new peer.

The transfer reuses the SIP task, SDP negotiation and audio path. During a TCP
handoff, each dialog owns its own bounded signalling flow; no extra SIP task
or media engine is started. Completed UDP transactions retain bounded replay
history; completed reliable transactions do not occupy those replay slots.
Receive-rate conversion uses the existing PCM converter, prepared before the
handoff. The established transmit format and speaker format remain unchanged.

This receiver supports **in-dialog blind transfers of UDP or TCP audio calls
to IPv4 SIP addresses**, including a change of signalling transport. Video
transfers, unrelated hostname targets and attended-transfer URI headers remain unsupported.
Unsupported requests are rejected without replacing the current conversation.

The replacement offer retains the active transmit codec and packet time. On
Spotpear with a 16 kHz microphone, the tested replacement dialog uses L16/16000
in both directions. Ordinary calls can still negotiate 48 kHz receive and
16 kHz transmit; that asymmetric combination is not currently offered by the
REFER replacement path.

A remote BYE ends the original conversation without cancelling an accepted
transfer. The ESP continues calling the destination and reports the result.
Hanging up on the ESP itself cancels the pending transfer. A registered transfer
to its configured account authority reuses that account's SIP Digest handling.
Other destinations do not inherit its credentials: a 401/407 challenge fails
that transfer explicitly. A destination failure preserves the original
conversation only if its caller has not already hung up.

`calling_timeout` is the single application limit for ordinary outgoing calls
and REFER replacement attempts. A positive value counts from INVITE submission,
after local media preparation. Entering remote ringing or receiving repeated
100/180/183 responses never restarts it. At expiry the owner sends CANCEL and,
for a live REFER subscription, one final `NOTIFY` with status 408. It retains the
candidate through the terminal SIP exchange. A crossed late answer is ACKed and
ended with BYE, without replacing the original conversation.

The component has **no built-in outgoing ringing limit**. An omitted
`calling_timeout` and an explicit `calling_timeout: 0s` both mean unlimited.
If a peer disappears after a provisional response, that outgoing call or transfer
can therefore remain pending until the user hangs up. SIP no-response and
transaction cleanup timers are separate protocol behavior and remain bounded.
After a configured deadline, a completely silent peer may require up to another
32 seconds of terminal cleanup before a new call is admitted; the phone does not
pretend to be idle while its SIP transaction still owns the line.

The maintained Home Assistant firmware packages explicitly supply this user
configuration, including every public YAML entrypoint:

```yaml
substitutions:
  voip_calling_timeout: 120s
```

Change the substitution to another duration, or `0s` for unlimited ringing.
Custom YAML users configure `voip_stack.calling_timeout` themselves. Durations
must fit the wrap-safe millisecond deadline range (at most 2147483647ms).
`ringing_timeout` now affects **incoming calls only**; it no longer supplies an
outgoing fallback. Both keys may be omitted independently. For example,
`calling_timeout: 0s` with `ringing_timeout: 30s` leaves outgoing ringing unlimited
and declines unanswered incoming calls after 30 seconds. Configurations that
previously used only a positive `ringing_timeout` receive specific migration
guidance to set `calling_timeout` explicitly.

The P4 phone package retains its 30-second incoming limit. Its outgoing limit
changes from the former inherited 30 seconds to the explicitly configured
120 seconds. This separation does not change media watchdogs or SIP Timer B,
which stops expiring once a provisional INVITE response arrives.

REFER event reporting has its own finite lease, as required by
[RFC 3515 section 3.4](https://www.rfc-editor.org/rfc/rfc3515.html#section-3.4)
and [RFC 6665 section 4.2.2](https://www.rfc-editor.org/rfc/rfc6665.html#section-4.2.2).
The first `NOTIFY` advertises the granted interval; subsequent notifications
report its remaining time. A finite attempt receives its configured duration
plus the existing SIP terminal completion allowance. An unlimited attempt uses
a renewable lease of two SIP transaction intervals. The subscriber refreshes
it with an in-dialog `SUBSCRIBE` for `Event: refer;id=<REFER CSeq>`. Lease expiry
or `Expires: 0` stops event reporting without cancelling the transfer. Reporting
a final outcome after unlimited ringing therefore requires a valid subscription;
subscription refresh never extends a finite calling deadline.
Accepted subscription refreshes update the dialog's Contact target through the
existing request-routing owner while preserving the established Route set.

Rebuild the ESP with the updated component to use this behavior.
Updating the Home Assistant integration alone does not update ESP firmware.
The Spotpear Ball V2 FULL profile has been checked with Waveshare S3 Audio,
including an occupied destination, immediate retry and hangup from both ends.
The TCP transfer path has also been checked on Spotpear Ball V2 FULL with HA
browser clients: all four UDP/TCP combinations, busy and connection-refused
responses, timeout, caller BYE during transfer, local cancellation, immediate
redial and parking/retrieval. SIP captures and decoded RTP were checked.
Other hardware and PBX combinations still need their own runtime tests.

## Phonebook and routing

```yaml
voip_stack:
  id: phone
  static_contacts:
    - name: Workshop
      ip: 192.168.1.44
      port: 5060
      rtp_port: 40000
      transport: udp
    - name: Front Gate
      ip: 192.168.1.45
```

Each static contact needs a `name` and an `ip`. Replace these example addresses
with the phones' actual LAN addresses. Static contacts stay on the ESP and work
without Home Assistant or a directory server. A PBX with LDAP support can also
supply a shared directory. Phone records use the literal SIP username in `uid`
and the percent-encoded SIP address in `labeledURI`. HA device IDs are optional
provisioning associations, not SIP identities.

Inbound INVITEs carry caller and destination identity. Incoming calls require a
recognized PBX line by default. To accept calls sent directly to the ESP, enable
`registration.accept_direct_calls: true`.
Optional [registration](esphome/components/voip_stack/REGISTRATION.md)
adds independent PBX accounts and a selected outgoing line; it does not replace
Home Assistant's trunk settings. In calls routed through HA, trunk numbers and
inbound DTMF routes are mapped by HA to local phonebook targets.

### Direct ESP-to-ESP calls

Two compatible ESP phones can exchange SIP and RTP directly on the LAN,
without Home Assistant or a SIP registrar. Keep the maintained FULL profile,
wiring, audio processing and calibration for each board. Merge these fragments
into its existing `voip_stack` block; they are not complete board profiles.
Replace the documentation addresses with actual fixed LAN addresses or DHCP
reservations.

Peer A, a P4 at `192.0.2.10`, calls the Box:

```yaml
voip_stack:
  id: phone
  ha_integration: false
  initial_contact: ""
  transport: udp
  sip_port: 5060
  registration:
    accept_direct_calls: true
    default_line: direct
  static_contacts:
    - name: Box
      ip: 192.0.2.11
      port: 5060
      rtp_port: 40000
      transport: udp
```

Peer B, a Box at `192.0.2.11`, calls the P4:

```yaml
voip_stack:
  id: phone
  ha_integration: false
  initial_contact: ""
  transport: udp
  sip_port: 5060
  registration:
    accept_direct_calls: true
    default_line: direct
  static_contacts:
    - name: P4
      ip: 192.0.2.10
      port: 5060
      rtp_port: 40000
      transport: udp
```

`registration.accept_direct_calls` is an opt-in on each receiving peer and
defaults to `false`. Answer with that phone's existing controls or answer
policy. The contact supplies the SIP endpoint; SDP negotiates the actual RTP
destinations. If the phone also has a registered HA account, select `direct`
for this call instead of the managed `ha` line:

```cpp
id(phone).start_call_on_line("Box", "direct", false, false);
```

Use `"P4"` on the Box for reverse audio. For P4-to-Box video, configure an
encoded source on the P4 and a compatible sink on the Box. Once that profile
has been qualified, `start_call_on_line("Box", "direct", true, false)` requests
send-only video alongside bidirectional audio. Camera privacy settings still
apply.

A 16 kHz wire stream can play through a 48 kHz speaker when the maintained
local audio path provides the conversion. Advertise compatible real formats
on both peers and retain the board profile's hardware clock settings.
Direct SIP has no HA transcoder. Matching JPEG alone is insufficient: an
800x800 P4 source is not automatically resized for a 320x240 Box sink.
Configure a size the actual source produces and the sink accepts, or use a
profile that implements local adaptation. Rewriting SDP dimensions does not
resize frames. These examples are schema-validated; physical audio/video
qualification of the chosen boards and geometry remains a separate step.

#### Runtime contacts and the optional native API

The native ESPHome API adapter is separate from a Home Assistant SIP server.
To expose the device's existing `add_contact` action, retain `api:` with
`custom_services: true` and replace `ha_integration: false` with
`ha_integration: { auto_register: false }`. This enables the native API surface
without automatically registering an HA PBX account or putting HA into the
direct SIP/RTP path. With `ha_integration: false`, that optional API action is
absent; local ESPHome automations and C++ controls remain available.

Call the native `add_contact` action with this `entry` argument:

```yaml
entry: "Box|192.0.2.11|5060|40000|sip_udp"
```

The equivalent local C++ operation is:

```cpp
id(phone).add_contact("Box|192.0.2.11|5060|40000|sip_udp");
```

Runtime additions live in the in-memory phonebook; they are not saved as new
YAML or persistent contacts across a reboot. `static_contacts` is compiled
into the firmware and recreates those contacts on every boot. Alternatively,
reapply a local boot automation. LDAP refreshes preserve manual contacts,
including these runtime additions and static entries. A conflicting identity
can reject the directory refresh rather than overwrite a manual endpoint;
use distinct peer names and routes. No HA device identifier or
controller-issued call identity is needed.

Ring groups, queues, conference memberships and conference ringing belong to
an account on the SIP PBX. In VoIP Stack, create the group with **Add group** in
Home Assistant, then select existing groups from the phone or group settings.
The ESP calls their ordinary SIP directory contacts; HA handles ringing,
queue policy and conference mixing. Another SIP PBX manages its own memberships.
LDAP and BLF continue to provide shared contacts and live phone status.

Firmware options `ring_groups`, `queues`, `conference_groups` and
`conference_ring`, their native text/switch platforms and their
`ha_integration` options have been removed. Remove those declarations from
custom YAML before generating new firmware. HA imports existing saved
memberships into native groups once; later reports from old firmware do not
replace the account settings. Installing this firmware does not change the
account's memberships.

The native HA adapter remains optional. Existing Call, answer, hangup, Assist,
phonebook and diagnostic controls keep their normal owners. Membership changes
in HA require no firmware upload or SIP re-registration. See the
[HA group and queue guide](https://github.com/n-IA-hane/esphome-intercom/blob/main/docs/GROUPS_AND_QUEUES.md)
for member selection and queue login/pause BLF keys.

### Home Assistant inbound routing

Provider/PBX trunks and automation routing belong to the optional Home
Assistant integration, never to ESP firmware. That integration keeps the same
shared phonebook as its canonical dial plan and offers two explicit trunk
inbound modes:

- **Direct** immediately follows the configured default phonebook target.
- **DTMF** answers the trunk leg and lets explicit digits select a phonebook
  extension; no digits use the configured default target.

An unknown explicit extension fails instead of falling through to another
destination. A separate experimental switch may expose a short Home Assistant
automation decision before Direct routing or the no-digits DTMF fallback.
Explicit DTMF digits always keep priority, and disabling that switch restores
the ordinary phonebook route.

After HA starts ringing, an ordinary HA state trigger with `for:` can redirect
the same unanswered call to another phonebook destination such as an ESP,
registered phone or Assist. The ESP remains a normal SIP peer and contains no
parallel automation dial plan.

See the main project's
[Automation Dial Plan](https://github.com/n-IA-hane/esphome-intercom/blob/main/docs/AUTOMATION_DIALPLAN.md)
guide for the exact config-flow semantics and native HA automation examples.

## Call lifecycle, triggers and conditions

FSM states: `IDLE`, `CALLING`, `REMOTE_RINGING`, `RINGING`, `CONNECTING`, `IN_CALL`, `TERMINATING`, and terminal outcomes `BUSY`, `DECLINED`, `CANCELLED`, `MEDIA_INCOMPATIBLE`, `TRANSPORT_UNREACHABLE`, `AUTH_REQUIRED_UNSUPPORTED`.

Triggers:

| Trigger | Fires |
|---|---|
| `on_ringing` | Inbound call starts ringing locally; provides `peer`. |
| `on_calling` | Outbound call enters `CALLING`; provides `peer`. |
| `on_dest_ringing` | The remote side reports ringing (180). Provides `peer`. |
| `on_call_progress` | The outgoing INVITE receives a provisional response above 100. Provides the numeric SIP `code`. |
| `on_in_call` | Media is established. Provides `peer`. Use `id(phone).was_auto_answered()` to detect an automatic answer with negotiated microphone transmission, including two-way paging. |
| `on_video_start` | Negotiated video media becomes active. Audio-only calls do not fire it. |
| `on_video_end` | Active video media ends or is removed from an established call. |
| `on_hangup` | Call ends normally; provides `peer` and `reason`. |
| `on_call_failed` | Call ends in a failure terminal state; provides `peer` and `reason`. |
| `on_idle` | FSM returns to idle. |
| `on_incoming_call` | Inbound INVITE parsed; provides `call_id`, `caller`, `callee`, `uri`. |
| `on_outgoing_call` | Outbound call placed. |
| `on_bridge_request` | An ESP-originated route explicitly targets the HA peer. |
| `on_destination_changed` | Selected destination changed; provides `destination`. |
| `on_phonebook_update` | Contact list changed; provides `destination`. |

Version 2026.10.1 adds `voip_stack.is_active`, which is true during call setup,
ringing and an established call. It is false during termination and terminal
states. Use `voip_stack.is_idle` when you specifically need the idle state.
Both conditions resolve the single stack automatically when no ID is supplied.

Conditions: `voip_stack.is_active`, `voip_stack.is_idle`, `voip_stack.is_ringing`,
`voip_stack.is_in_call`, `voip_stack.is_calling`, `voip_stack.is_incoming`,
`voip_stack.destination_is`, and `voip_stack.is_ha_destination`.

## Actions

Call control:

| Action | Meaning |
|---|---|
| `voip_stack.start` | Call the selected destination. |
| `voip_stack.stop` | Hang up / cancel. |
| `voip_stack.call_toggle` | Start when idle, stop otherwise. |
| `voip_stack.answer_call` | Answer ringing inbound call. |
| `voip_stack.decline_call` | Decline with optional reason. |
| `voip_stack.call` | Dial a destination string. Local phonebook matches go direct; unresolved targets route through HA. |
| `voip_stack.set_remote_endpoint` | Point the next call at an explicit address. |

Phonebook actions: `voip_stack.next_contact`, `voip_stack.prev_contact`,
`voip_stack.add_contact`, `voip_stack.remove_contact`,
`voip_stack.set_contact`,
`voip_stack.flush_contacts` and `voip_stack.set_ha_peer_name`.

Audio and diagnostic actions: `voip_stack.set_volume`,
`voip_stack.set_mic_gain_db`, and `voip_stack.publish_entity_states`.

## Entities

`voip_stack:` alone enables the local SIP/RTP engine. HA discovery, card mirror
state and diagnostics are exposed by declaring the native
platform entities you need:

| Platform | Type | Content |
|---|---|---|
| `text_sensor` | `state` | Current FSM state. |
| `text_sensor` | `caller` | Current/last caller identity. |
| `text_sensor` | `destination` | Currently selected dial-plan target. |
| `text_sensor` | `last_reason` | Last terminal outcome. |
| `text_sensor` | `contacts` | Published local contact list. |
| `text_sensor` | `transport` | Active signaling transport. |
| `text_sensor` | `sip_snapshot` | SIP and media details captured on call or configuration changes. Run `voip_stack.dump_diagnostics` for current counters. With `audio_debug: true`, active calls also sample every 500 ms. |

The following manual surface is for configurations with automatic HA integration
disabled (`ha_integration: false`). With native HA enabled, its state and routing
entities already exist; only optional diagnostic sensors need an
explicit declaration:

```yaml
text_sensor:
  - platform: voip_stack
    type: state
    name: VoIP State
  - platform: voip_stack
    type: caller
    name: VoIP Caller
  - platform: voip_stack
    type: destination
    name: VoIP Destination
  - platform: voip_stack
    type: last_reason
    name: VoIP Last Reason
  - platform: voip_stack
    type: contacts
    name: VoIP Contacts

text:
  - platform: voip_stack
    type: extension
    name: VoIP Extension
```

Declared entities:

```yaml
switch:
  - platform: voip_stack
    active: { name: Call Active }
    auto_answer: { name: Auto Answer }
    dnd: { name: Do Not Disturb }

number:
  - platform: voip_stack
    master_volume: { name: Call Volume }
    mic_gain: { name: Call Mic Gain }

button:
  - platform: voip_stack
    call: { name: Call }
    next_contact: { name: Next Contact }
    previous_contact: { name: Previous Contact }
    decline: { name: Decline }
```

### Optional account media processing sensor

VoIP Stack HA exposes media processing as a diagnostic sensor of the SIP
account. No ESP API action or automatic on-screen label is required. The sensor
summarizes the account's active calls; per-call attributes distinguish individual
legs and media directions. It can report `unknown` or `mixed`, so a single value
must not be interpreted as proof that this ESP leg uses a particular codec or
route. A direct SIP call outside HA is not observable by that HA sensor.

To consume it on an ESP, use the existing ESPHome `homeassistant` text sensor.
Choose the **actual entity ID** of the account's media processing sensor in HA
and replace the example substitution below. This example adds no display content;
your own YAML decides whether and how to present the state.

```yaml
substitutions:
  account_media_processing_entity: sensor.replace_with_actual_account_media_processing

text_sensor:
  - platform: homeassistant
    id: account_media_processing
    entity_id: ${account_media_processing_entity}
    internal: true
```

For copied custom YAML, remove `voip_stack` text sensor type `media_diagnostics`
and API action `set_pbx_media_diagnostics`. SIP Call-ID, routing and media ownership
continue to belong to the SIP dialog, independently of this optional HA entity.

### Contact selection migration

Replace `use_ha_as_first_contact` with `initial_contact`. For an explicit initial
destination, use its SIP username, number or full `sip:` URI. With a registered
line, the normal account routes that destination even when LDAP is unavailable.
A full SIP URI does not bypass a selected registered line: its URI stays in
the request while the account keeps its registrar/proxy next hop and identity.
A direct line needs a usable URI or an existing local contact endpoint. The empty
default selects the first contact in ASCII case-insensitive alphabetical name
order, then canonical SIP username and stable identity/account/route tie-breaks.
This is not locale collation for accented names. Manual next/previous/contact selection is retained on refresh.
An explicit target never silently falls back to another directory row.

The automatic empty-target choice skips the selected contact line's own SIP
address, including static contacts and directory rows without a provider account.
It does not mistake the same username at another SIP host for that account. An
all-self list remains unselected until an eligible row arrives. Explicit initial
targets and manual selection can still choose those rows.

The maintained packages use an empty initial target unless
`voip_initial_contact` is configured. After upgrading, the first alphabetical
entry can therefore be a group or service; HA is not given automatic priority.
Set the substitution to the desired SIP destination to keep a specific startup
selection. BLF subscriptions and contact-list actions use contact/account
identities, so a renamed entry can move without inheriting another row's state.

LDAP excludes the configured SIP account's own canonical address when that
identity is available. Explicit external LDAP credentials without an associated
SIP account cannot identify a self row automatically; such a row may remain.
The hardware node name and LDAP bind username are not treated as SIP aliases,
because doing so can hide a different account with a matching label or username.

Remove the retired `delete_contact_missing_from` option and firmware
`voip_stack.set_contacts` CSV action. Use `ldap_directory` for a synchronized
snapshot, `static_contacts` for local YAML contacts, and `add_contact`,
`remove_contact` or `flush_contacts` for deliberate local runtime edits. HA's
central JSON `set_contacts` service is a separate supported interface.

## Configuration reference

| Option | Default | Meaning |
|---|---|---|
| `transport` | `udp` | SIP signaling transport, `udp` or `tcp`. RTP is always UDP. |
| `sip_port` | `5060` | Local SIP port. |
| `rtp_port` | `40000` | Local RTP port. |
| `udp_max_payload` | `1200` | RTP payload budget. |
| `microphone` / `microphone_source` | none | TX audio source. |
| `speaker` | none | RX audio sink. |
| `audio.codecs` | required | Ordered declared codecs with separate ordered TX/RX format lists. |
| `static_contacts` | `[]` | YAML dial plan. |
| `extension` | `""` | Local SIP extension/user part. |
| `caller_images` | `false` | Advertise caller image support on REGISTER and expose a validated SIP Call-Info photo link to the display. |
| `tone_country` | `ITU` | Select [local call progress tones](#what-you-hear-when-calling) or `"OFF"`. |
| `distinctive_ringtones` | `{}` | Map SIP Alert-Info keys to local audio_file IDs for [distinctive ringtones](#distinctive-ringtones). |
| `paging_auto_answer_peers` | `[]` | Trusted source IPv4 addresses for per-call direct paging; at most 16 retained. |
| `registration.accounts[].allow_paging_auto_answer` | `false` | Allow per-call paging from that matched manual PBX account. |
| `initial_contact` | `""` | Initial SIP username, number or URI. Empty selects the first alphabetical contact. Explicit targets remain usable without LDAP on the selected SIP line. |
| `ringing_timeout` | omitted | Incoming unanswered-call deadline only; omitted or `0s` leaves it unlimited. |
| `calling_timeout` | omitted | Total outgoing INVITE and REFER attempt, including remote ringing. Omitted or `0s` is unlimited. Maintained packages explicitly supply the user substitution `voip_calling_timeout: 120s`. |
| `dc_offset_removal` | `false` | Remove DC bias on TX. |
| `audio_debug` | `false` | Verbose audio-path diagnostics. |
| `buffers_in_psram` | `false` | Place VoIP-owned buffers in PSRAM. |
| `task_stacks_in_psram` | `false` | Place signaling and media-transport task stacks in PSRAM where supported. |
| `audio_task_stacks_in_psram` | `false` | Independently place the realtime `voip_tx`/`voip_rx` task stacks in PSRAM. |
| [`tx_noise_suppression`](esphome/components/voip_stack/README.md#optional-call-microphone-noise-suppression) | omitted | Experimental `nsnet2` or `nsnet3` for outgoing call audio. Requires an Audio Stack microphone delivering mono 16-bit PCM at 16 kHz on S3 or P4 with PSRAM. |
| `tx_task_core` | `0` | On dual-core S3 and P4, select `1` to move microphone encoding and transmission away from a busy AFE feed task. Check playback and display deadlines under concurrent load. Receive stays on core 0. |
| `tx_task_stack_size` | `12288` | Realtime transmit task stack in bytes, minimum 4096. Change only from measured high-water marks. |
| `rx_task_stack_size` | `12288` | Realtime receive task stack in bytes, minimum 4096. Change only from measured high-water marks. |
| `video.codec` | required with `video:` | Compile exactly one video backend: `jpeg` or `h264`. |
| `video.camera_id` | none | Standard ESPHome camera JPEG source; valid only with `codec: jpeg`. |
| `video.source` / `video.sink` | none | Encoded source and/or sink matching the selected codec. |
| `video.offer_payload_type` | `26` / `103` | Static PT 26 for JPEG; dynamic PT 103 by default for H.264. |
| `network_socket_headroom` | `0` | Extra lwIP sockets reserved at validation. |

Removed options rejected with migration guidance: `processor_id`, `aec_reference_delay_ms`, and the old `aec:` switch platform. Software audio processing belongs to `esp_audio_stack`.

## Resource notes

- The mic ring buffer and TX chunk exist only when a mic path is configured.
- There is no speaker ring, speaker task or AEC reference buffer inside `voip_stack`; incoming audio is written directly to the configured ESPHome speaker.
- `buffers_in_psram` affects only VoIP-owned staging buffers.
- Keep RTP payloads inside `udp_max_payload`; raising it above the real path MTU trades a compile error for intermittent one-way audio.

## Scope and known boundaries

- Optional SIP registration supports Digest authentication for managed HA and manual PBX accounts; direct calling remains available without registration.
- SIP over UDP/TCP only; no TLS signaling and no SRTP.
- RTP media is UDP in both signaling modes and requires UDP reachability.
- Audio supports explicitly declared PCM and optional G.722/Opus within the
  supported rate/format matrix. Opus is currently admitted only on supported S3
  VoIP-only profiles; the validator rejects FULL/P4 Opus configurations.
- Established calls accept audio hold/resume through re-INVITE with `sendonly`,
  `recvonly`, `inactive` or legacy `c=IN IP4 0.0.0.0`, retaining the existing call and
  media owners and the negotiated codec/RTP mappings. Ordinary inactive streams
  retain RTCP; streams with a zero connection address send neither RTP nor RTCP.
  After reception resumes, a valid source on the negotiated IP may restart with
  both a new RTP source port and a new SSRC. Further accepted reoffers preserve
  the pending receive reset until the first valid audio packet is admitted.
- Initial audio offers with `inactive` or `c=IN IP4 0.0.0.0` still receive
  `488 Not Acceptable Here`. In-dialog codec migration is unsupported. Rejected
  proposals preserve the established dialog and media configuration for a later
  resume or BYE.
- Incoming calls require a recognized configured PBX account unless direct
  calls are explicitly enabled. The phonebook is not an inbound allowlist.
  Plain SIP/RTP belongs on a trusted LAN/VPN or behind your firewall/SBC policy.

## Provenance and license

This component is the SIP engine of the [`esphome-intercom`](https://github.com/n-IA-hane/esphome-intercom) platform, where it is exercised together with its Home Assistant integration, Lovelace card, maintained device YAMLs and full-experience packages. Higher layers remain in the intercom repository; this repository tracks the component itself, and `SOURCE.md` records its extraction origin and scope.

The repository also carries a small internal `ring_buffer` component used by
`voip_stack` for CAPS-aware RTP/audio buffering. It is not a user-facing YAML
component.

Project-authored code is MIT-licensed. Optional codec dependencies retain their
own licenses. See [Third-party notices](THIRD_PARTY_NOTICES.md) for the Opus
copyrights, license texts and materials to include when distributing firmware.

## Codec profiles and media route

Maintained FULL packages explicitly declare PCM: 16 kHz TX with 20 ms preferred
and 10 ms available, 48 kHz RX with 10 ms preferred and 16 kHz receive alternatives.
Opus remains the maintained S3 VoIP-only choice. G.722 is an optional 64 kbit/s
wideband codec using 16 kHz PCM and an 8 kHz RTP timestamp clock. Its direct
Espressif backend uses `esp_audio_codec` 2.7.0 by default.
Only pre-v3 P4 boards require 2.5.0. ESPHome selects
the P4 target from the board or the `engineering_sample` setting at build time.

Optional codec modules are compile-gated. Adding G.722 or Opus alongside PCM
retains both only when both are declared. No codec is inserted as a fallback.
The existing microphone and speaker adapters keep PCM boundaries separate
from network codecs. Resource preparation must succeed before starting media.

When PCM is the first configured RX format, compatible PCM and decoded G.722
use that PCM rate for local speaker playback. Conversion reuses the receive
worker and its prepared buffers; the negotiated network rate and packet time
stay unchanged. G.722-only configurations keep their native 16 kHz playback.

Opus PCM accepts 8/12/16/24/48 kHz and 10/20 ms frames. RTP always advertises
`opus/48000/2`, including mono streams, as required by
[RFC 7587](https://www.rfc-editor.org/rfc/rfc7587.html#section-7).
The validator rejects FULL/P4 Opus configurations.

ESP32-S3 phones that transmit Opus use fixed-point arithmetic by default.
This avoids a transmit stack overflow and keeps up with 20 ms audio packets.
If you built 2026.12.1 before the 17 December fix, rebuild and upload with
the updated component. No YAML changes are needed for the default settings.
An explicit floating-point override takes precedence and triggers a warning.
Receive-only phones keep ESPHome's decoder default.

See the [codec guide](https://github.com/n-IA-hane/esphome-intercom/blob/main/docs/ESP_AUDIO_CODECS.md)
for declaration, package defaults, resource implications and migration.

An incoming INVITE without SDP is answered with an offer in the 200 response.
Capture and playout remain inactive until the matching ACK supplies a compatible
answer. The final answer determines packet duration, receive conversion and
microphone ownership. A missing or invalid answer ends the confirmed dialog
through its normal BYE transaction.

SIP registration is not required for direct calls. With
`registration.accept_direct_calls: true`, a compatible SIP peer can call the ESP
without Home Assistant. Outgoing direct calls remain available through static
contacts or SIP URIs. HA conversion is a fallback when
the two legs cannot negotiate compatible media; an attempted fallback alone
does not prove that conversion is active.

The SIP snapshot and requested diagnostic dump report the actual negotiated TX
and RX formats. The former `media_route` sensor and `set_media_route` command
are retired. Media compatibility and conversion follow the SIP/SDP contract.

## Run the native regressions

The native suite compiles production C++ with host adapters and exercises SIP
socket paths, transaction cleanup and PCM conversion. It does not run an ESP
scheduler or prove physical audio quality. Use Python with ESPHome and pytest,
plus a C++20-capable compiler, `pkg-config` and the native Opus development library
(`libopus-dev` on Debian/Ubuntu). PCM and mixed-codec tests also require the
real audio library. LDAP wire checks use `ldap3`, `ldaptor` and Twisted; the
TLS/digest adapters require OpenSSL development headers (`libssl-dev`). Install
the native dependencies above and the pinned server packages before running:

```sh
python -m pip install pytest==9.0.3 ldap3==2.9.1 ldaptor==21.2.0 Twisted==26.10.0
git clone --branch v4.1.0 --depth 1 https://github.com/esphome-libs/esp-audio-libs.git .test-deps/esp-audio-libs
git -C .test-deps/esp-audio-libs rev-parse HEAD
ESP_AUDIO_LIBS_SOURCE="$PWD/.test-deps/esp-audio-libs" python -m pytest -q
```

The runtime test dependency is **4.1.0**, revision
`e06373fa41529064cb852e2312a32a8148ddaaac`, matching the manifest generated by
ESPHome 2026.12.0 at
`96ac1ea5ace2297abaa705608b70e30861b324ae`. CI generates that manifest and
checks the dependency before running the native tests. Its separate
`older-library-compatibility` matrix entry tests 4.0.1 at
`891fdfc531ad38d9e90b5e9088be60a66c82ed4c`; this is a backward compatibility
check, not evidence of the current firmware dependency. Each JUnit artifact
preserves its actual dependency revision. Missing DSP sources fail the PCM
test instead of silently skipping it. Firmware dependency selection remains
owned by ESPHome/IDF; these host-test pins do not override it.

## Before opening an issue

Reproduce the problem with the current maintained release/profile. Open the
ESPHome device logs and, on firmware built with ESP VoIP Stack 2026.10.0 or newer,
press **VoIP Diagnostics** during the fault and again after hangup. For a
custom configuration, use:

```yaml
button:
  - platform: template
    name: VoIP Diagnostics
    entity_category: diagnostic
    on_press:
      - voip_stack.dump_diagnostics:
          id: voip
```

Replace `voip` with your configured ID (`phone` in maintained Intercom profiles).
Keep the logger at INFO or above and attach each complete `BEGIN v=1` / `END v=1`
block. This action works with `audio_debug: false`; it does not enable SIP/RTP
packet tracing. Overlapping requests and requests within one second are ignored. Output is
split across normal ESPHome loop turns. Call state, media configuration and
counters are collected when requested, retained in one bounded temporary
snapshot, and released when printing finishes. Untracked metrics are unavailable, not zero. The short call hash is
for correlating a dump without printing the complete Call-ID.

In `rx_jitter`, `drops` counts discard/window-realignment events. One event can
remove several queued frames. From 2026.11.0, `discarded_frames` counts the buffered frames
actually removed; explicit session resets are excluded. These local playout
counters are distinct from network packet loss, which requires checking RTP
sequence numbers. The `rx_drops` queue summary retains its event-count meaning.

While media is active, VoIP Stack holds a native ESPHome Wi-Fi roaming
suppression request. Periodic access-point scans resume after the call once
all requesting components have released their requests. This prevents new
post-connect scans; it does not cancel a scan already in progress or replace
normal Wi-Fi disconnection recovery.

This action is available from 2026.10.0; older firmware must be rebuilt and
uploaded before it can expose it. Include the exact version you tested.

For device-wide memory information, include the native ESPHome `debug` sensor
readings when available. The component dump reports its own buffers and state;
system heap and PSRAM measurements remain with ESPHome/ESP-IDF diagnostics.

Include:

- Exact board/model and ESP32 variant/revision, if known.
- ESPHome version and ESP VoIP Stack tag or commit.
- Complete relevant VoIP YAML and the microphone/speaker configuration.
- Calling direction, SIP transport (`udp` or `tcp`), and peer/PBX software and
  version. Identify the route exercised: `direct`, managed `ha`, or a manual PBX
  account; include its `account_id` and registrar when registration is enabled.
- Negotiated codec and packet time (`ptime`), if known.
- Category: signaling, RTP, audio, DTMF, re-INVITE, video, teardown or other.
- Reproduction steps, expected behavior, actual behavior, boot log, diagnostic
  blocks and relevant SIP/RTP logs. Include both sides where available.

Never publish SIP passwords, authentication headers, API keys, tokens or other
credentials. Review YAML, logs and packet captures before uploading them.
A dump describes state and counters; packet captures may still be needed to
investigate protocol timing. Issues without enough information to reproduce
or classify the problem may be closed as incomplete.

If you ignore these instructions and open a useless issue anyway, I'll get pissed off like there's no tomorrow.

## Support the project

If this project is useful to you, [consider sponsoring its development](https://github.com/sponsors/n-IA-hane). Contributions help fund development tools, services and test hardware.
