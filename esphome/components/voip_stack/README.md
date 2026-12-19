# voip_stack

`voip_stack` is the ESP SIP phone component. It owns SIP signaling, SDP
offer/answer, RTP media, phonebook selection and call snapshots. It does not
own echo cancellation.

It can run in two supported shapes:

- **Standalone native ESPHome audio**: bind `voip_stack` directly to standard
  ESPHome `microphone` and/or `speaker` components. This is the right path for
  devices whose hardware already returns processed audio, for example XMOS
  front-ends, DSP codecs, or simple tests with native I2S mic/speaker.
- **Audio stack facade**: bind it to the microphone/speaker exposed by
  `esp_audio_stack`. This is the maintained path when software AEC, AFE, codec
  routing, TDM reference, dual-bus sync, media player, Voice Assistant or Micro
  Wake Word share the same audio backend.

The component negotiates explicit PCM per direction. TX and RX sample rate,
PCM format and packet duration can differ. Standard SDP media mappings remain
usable in both advertised directions; `ptime` expresses the local receive
preference and `maxptime` bounds that receive envelope. One-way endpoints
advertise only their actual audio direction. Absent hardware does not contribute
an invented format. AFE/AEC capture stays 16 kHz/s16/mono because Espressif esp-sr
exposes that surface; receive playback can use its declared 48 kHz format.

Use ESPHome **2026.12.0 or newer**. See the
[2026.10.1 upgrade steps](../../../README.md#earlier-upgrades-from-2026101) for custom
Opus format sets and duplicate native HA actions.

## One VoIP stack per ESP

The component currently supports one `voip_stack` instance per ESP firmware.
Its switches, numbers, buttons, text entities and text sensors resolve that
instance automatically, so examples omit the optional `voip_stack_id` field.
Keep the stack's explicit `id`, such as `phone`, when actions or lambdas refer
to it. Microphone and speaker IDs still select the actual audio endpoints and
must be kept where needed.

## Audio capabilities

The endpoint capability is inferred from the YAML wiring:

| YAML wiring | Published endpoint mode | Runtime behavior |
|---|---|---|
| `microphone`/`microphone_source` + `speaker` | `full_duplex` | Sends mic audio and plays remote audio. |
| `microphone`/`microphone_source` only | `mic_only` | Sends mic audio; incoming audio is ignored. |
| `speaker` only | `speaker_only` | Plays incoming audio; no mic TX task is created. |

REGISTER and Contact establish the signaling route. SDP advertises the actual
codec mappings and receive envelope. Media capability decisions do not use an
endpoint text sensor. Dynamic contacts come only from LDAP; static YAML contacts
and the structured `add_contact` action remain available for local dial plans.

## Compile-time shape

`voip_stack` now defines its own local compile flags from YAML:

- `USE_ESPHOME_VOIP_STACK_MIC` is emitted only when the component has
  `microphone:` or `microphone_source:`.
- `USE_ESPHOME_VOIP_STACK_SPEAKER` is emitted only when the component has `speaker:`.
- `USE_ESPHOME_VOIP_CALLER_IMAGES` is emitted only with `caller_images: true`.

This keeps the VoIP TX path out of speaker-only builds and keeps the
VoIP RX-to-speaker code out of mic-only builds, even if some other ESPHome
component in the same firmware uses a microphone or speaker.

The only always-present pieces are the finite-state machine, phonebook,
transport listener/client and control signaling.

## Minimal full-duplex example

Merge this fragment into an ESP32 configuration that already declares the
`rx_i2s` and `tx_i2s` clock buses. The GPIOs are examples to adapt to the board.

```yaml
microphone:
  - platform: i2s_audio
    id: native_mic
    adc_type: external
    i2s_audio_id: rx_i2s
    i2s_din_pin: GPIO11
    channel: right
    sample_rate: 16000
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
          # Prefer the native 16 kHz / 20 ms microphone stream.
          - {sample_rate: 16000, frame_ms: 20}
          - {sample_rate: 16000, frame_ms: 10}
          # This real alternative makes 48 kHz usable in both directions.
          - {sample_rate: 48000, frame_ms: 10}
        rx:
          # Prefer 48 kHz / 10 ms; accept 20 ms within the receive envelope.
          - {sample_rate: 48000, frame_ms: 10}
          - {sample_rate: 48000, frame_ms: 20}
          - {sample_rate: 16000, frame_ms: 20}
          - {sample_rate: 16000, frame_ms: 10}
```

Use `microphone_source:` when the ESPHome microphone is wider than the VoIP
stream and `voip_stack` must select a channel or bit depth. For example, an
I2S microphone can expose 32-bit stereo while SIP/RTP should send 16-bit mono.

Use `microphone:` when the referenced microphone already exposes the exact PCM
stream declared by the first `audio.codecs` TX format. This is the normal shape with
`esp_audio_stack`, because its microphone platform already publishes the
post-AEC/AFE clean microphone stream. Maintained AEC/AFE profiles publish
`16000:s16le:1` toward VoIP. The examples above use that native 16 kHz TX
preference and a real 48 kHz TX alternative, with 48 kHz preferred for RX.
The send budget defaults to 1200 bytes; receive wire and decoded PCM storage
are bounded separately, allowing mono S16 at 48 kHz/20 ms. Registered SIP phones
and PBXs negotiate these alternatives through ordinary SDP.

### Optional call microphone noise suppression

Add `tx_noise_suppression: nsnet2` under the existing `voip_stack` entry
to filter outgoing voice only. The alternative is `nsnet3`. Omit the
option to exclude this adapter, its model and its buffers from the firmware.
The maintained board presets leave it out.

Use the ordinary ESP Audio Stack `microphone` on an ESP32-S3 or ESP32-P4
with PSRAM. The microphone format must be mono signed 16-bit PCM at 16 kHz.
Keep the calibrated wake microphone connected to Micro Wake Word.
The phone processes its own copy after microphone capture and before wire
rate conversion and encoding. Assist, wake detection and received audio
keep their existing streams. The optional stage runs in the TX task and
preserves the negotiated RTP packet duration.

If AFE already suppresses noise, enabling both stages can attenuate speech
twice. Compare calls with **Noise Suppression** on the shared AFE turned off
before deciding which stage to use. The phone never changes that switch.
The shared switch also affects other consumers of that microphone.
Prefer standalone AEC for an isolated comparison.

The model is packed from ESP-SR into the OTA application image. Check the
image size and free PSRAM on the actual device. NSNet2 processes 512 samples
per hop (32 ms), NSNet3 processes 256 (16 ms). The adapter primes one hop
with silence in addition to the model's own delay. It reuses two scratch
buffers and creates fresh recurrent state for each media epoch. If inference
fails, a warning is logged and subsequent packets use ordinary microphone
audio until the next stream. These options are experimental. A lower noise
level does not establish improved speech intelligibility.

## Software AEC and AFE

`voip_stack` does not own echo cancellation. Import `esp_audio_stack` plus the
processor you want, attach that processor to `esp_audio_stack`, then give
`voip_stack` the resulting clean microphone and speaker surfaces:

```yaml
external_components:
  - source: github://n-IA-hane/esphome-audio-stack@main
    components: [esp_audio_stack, esp_aec]
  - source: github://n-IA-hane/esphome-voip-stack@main
    components: [voip_stack]

esp_aec:
  id: aec_processor
  mode: sr_low_cost

esp_audio_stack:
  id: audio_stack
  processor_id: aec_processor
  sample_rate: 48000
  output_sample_rate: 16000
  # pins / codec / reference topology go here

microphone:
  - platform: esp_audio_stack
    id: clean_mic

speaker:
  - platform: esp_audio_stack
    id: stack_speaker

voip_stack:
  id: phone
  microphone: clean_mic
  speaker: stack_speaker
  audio:
    codecs:
      - codec: pcm
        tx:
          # Prefer the native 16 kHz / 20 ms microphone stream.
          - {sample_rate: 16000, frame_ms: 20}
          - {sample_rate: 16000, frame_ms: 10}
          # This real alternative makes 48 kHz usable in both directions.
          - {sample_rate: 48000, frame_ms: 10}
        rx:
          # Prefer 48 kHz / 10 ms; accept 20 ms within the receive envelope.
          - {sample_rate: 48000, frame_ms: 10}
          - {sample_rate: 48000, frame_ms: 20}
          - {sample_rate: 16000, frame_ms: 20}
          - {sample_rate: 16000, frame_ms: 10}
```

Audio Stack currently supports one instance per ESP. Its microphone and speaker
bind to it automatically; `esp_audio_stack_id` can be omitted.


For the full Espressif AFE pipeline, import `esp_afe` instead of `esp_aec`:

```yaml
external_components:
  - source: github://n-IA-hane/esphome-audio-stack@main
    components: [esp_audio_stack, esp_afe]
  - source: github://n-IA-hane/esphome-voip-stack@main
    components: [voip_stack]

esp_afe:
  id: afe_processor
  type: fd
  mode: high_perf

esp_audio_stack:
  id: audio_stack
  processor_id: afe_processor
  sample_rate: 48000
  output_sample_rate: 16000
```

## Microphone-only and speaker-only

Mic-only:

```yaml
voip_stack:
  id: phone
  microphone: processed_mic
```

Speaker-only:

```yaml
voip_stack:
  id: phone
  speaker: local_speaker
```

These are first-class modes, not degraded modes. They are useful for split
installations, paging speakers, monitor/listen devices, and hardware that
already exposes only one audio direction.

## Removed legacy AEC and AFE options

Standalone `voip_stack` AEC has been removed.

Removed options:

| Removed | Replacement |
|---|---|
| `voip_stack.processor_id` | Configure `processor_id` on `esp_audio_stack`. |
| `voip_stack.aec_reference_delay_ms` | Configure AEC/AFE reference buffering on `esp_audio_stack`. |
| `switch: platform: voip_stack, aec:` | Use `esp_audio_stack`, `esp_aec` or `esp_afe` controls. |

Reason: `voip_stack` is not the right owner for I2S timing, speaker reference
capture or AFE cadence. When software processing is required, `esp_audio_stack`
owns the audio graph and exposes normal ESPHome microphone/speaker interfaces
back to `voip_stack`.

## Transport

SIP is the only call-control protocol. `transport` selects only the SIP signaling
transport exposed by this phone. RTP audio remains UDP in both modes.

SIP/UDP signaling:

```yaml
voip_stack:
  id: phone
  transport: udp
  sip_port: 5060
  rtp_port: 40000
```

SIP/TCP signaling:

```yaml
voip_stack:
  id: phone
  transport: tcp
  sip_port: 5060
  rtp_port: 40000
```

RTP media remains UDP for both signaling transports. Setting `transport: tcp`
does not tunnel audio over TCP; it makes SIP INVITE/ACK/BYE use TCP while SDP
still negotiates RTP/UDP media.

## Phonebook and HA routing

Contacts can be declared directly in `voip_stack` for installs that do not
want HA to be the only phonebook source. HA-managed sync through
`sensor.voip_phonebook` is still the recommended path for normal installs;
static contacts are for offline installs, diagnostics, direct SIP peers that
must exist before HA connects, or tiny fixed systems:

```yaml
voip_stack:
  id: phone
  transport: udp  # SIP signaling transport only; audio is always RTP/UDP.
  static_contacts:
    - name: Workshop
      ip: 192.168.1.44
      port: 5060
      rtp_port: 40000
    - name: Front Gate
```

`name` is required. `ip`, `port`, `rtp_port`, and `transport` are optional.
When `transport` is omitted, the contact uses the component SIP signaling
transport (`transport: udp` or `transport: tcp` on `voip_stack`). A name-only
contact is a logical target that can be routed through the selected SIP account.

Runtime YAML automations can mutate the local dial plan with
`voip_stack.add_contact`, `voip_stack.remove_contact` and
`voip_stack.flush_contacts`. These local actions do
not replace LDAP provisioning. Home Assistant serves the central directory via
LDAP, using public SIP usernames and routes as identities.

The Home Assistant native call command is
`start_call_on_line(dest, line, send_video, receive_video)`. The ESP creates its
own SIP Call-ID. `hangup_call_if_id(call_id)` affects only the matching dialog.
Managed provisioning uses `register_ha_account()` with no arguments after the
account fields are set. Hardware renames do not rename an existing SIP account.

Custom configurations must remove the retired `endpoint` text sensor and
`phonebook_subscribe` package, update the HA integration and rebuild ESP
firmware. No JSON roster, private SDP attribute or media-route command is
required. Keep `api.custom_services: true` when using native HA provisioning.

Optional registered accounts use the same SIP owner as direct calls and support
Digest authentication. REGISTER admission does not depend on LDAP delivery.
The phonebook remains an outbound dial plan; normal registered-line/direct-call
admission, busy/DND and SDP validation apply to incoming calls.

## SIP automation hooks

SIP-aware hooks expose the call identity directly:

```yaml
voip_stack:
  id: phone
  on_incoming_call:
    then:
      - logger.log:
          format: "incoming call_id=%s caller=%s callee=%s uri=%s"
          args: [call_id.c_str(), caller.c_str(), callee.c_str(), uri.c_str()]
  on_outgoing_call:
    then:
      - logger.log:
          format: "outgoing call_id=%s caller=%s callee=%s uri=%s"
          args: [call_id.c_str(), caller.c_str(), callee.c_str(), uri.c_str()]
  on_bridge_request:
    then:
      - logger.log:
          format: "bridge request call_id=%s caller=%s callee=%s uri=%s"
          args: [call_id.c_str(), caller.c_str(), callee.c_str(), uri.c_str()]
```

`on_bridge_request` fires for ESP-originated routes that explicitly target the
HA peer. HA-side dial-plan decisions are exposed as Home Assistant bus events
and services by `voip_stack`.

## Caller image delivery

An incoming caller's picture can accompany the SIP INVITE. Merge this
fragment into an existing phone configuration with a display and a registered
line. It works independently of [LDAP contact photos](../../../docs/LDAP_DIRECTORY.md#optional-contact-photos-and-categories).

```yaml
voip_stack:
  caller_images: true
```

By default the option is off. When enabled the phone appends the product
`Call-Info-Icon/1` to `ESPHome-VoIP-Stack` in the REGISTER User-Agent.
A PBX can use this capability to choose which phones receive a picture link.

The phone accepts an icon only on an admitted initial INVITE addressed to
that line's registered Contact user or account username. It checks the
active registration and the registrar's source IP, plus the registered UDP
port or the original TCP connection. Direct calls, outbound proxy routes
and a different connection from the same IP cannot provide an icon. The
caller name and From address never authorize a photo.

The [Call-Info field](https://www.rfc-editor.org/rfc/rfc3261.html#section-20.9)
must carry a single unambiguous `<URL>;purpose=icon` entry. The separate
auto-answer header can coexist with it. The URL must use HTTP or HTTPS,
match the configured registrar host exactly and fit in 512 bytes. The
HTTP port may differ from the SIP port. The PBX chooses the path and
optional query. For example, a phone registered with `pbx.example.org`
can receive this header.

```text
Call-Info: <https://pbx.example.org/portraits/reception.png?size=small>;purpose=icon
```

Embedded credentials, fragments, parent directory segments, invalid escapes
and control characters are rejected. Missing or invalid metadata leaves the
call and its audio negotiation unchanged.

With `USE_ESPHOME_VOIP_CALLER_IMAGES` defined, read
`id(phone).get_incoming_photo_url()` and `id(phone).get_incoming_photo_host()`
on the main loop in `on_ringing` or `on_in_call`. Both return borrowed strings.
The host excludes the port. Both become empty when the call ends or the
connected identity changes. Stop pending image loads on `on_peer_changed`,
`on_hangup` and `on_call_failed`, and check the current call again before
displaying a result. The SIP component never downloads the image. The
display must check the allowed HTTP origin, path and image format for its
server and keep the private URL out of logs.

## Optional entity platforms

Declare only the native ESPHome platforms an endpoint needs:

- `auto_answer`
- `dnd`
- `master_volume`, only when a speaker is configured
- `mic_gain`, only when a mic is configured

When the speaker path ends at Audio Stack, Native's Master Volume and
`voip_stack.set_volume` address the shared Audio Stack master, including other
mixer inputs. The alias follows external changes and zero without restoring a
second saved volume. When an Audio Stack Master number is declared, Native uses
its existing control and persistence, and both numbers show its requested
percentage. Audio playout reads the effective master gain directly from Audio
Stack. Speaker mute and per-input gain retain their own controls.
Standard speakers keep Native's existing saved volume behavior.

With native HA integration enabled, the component creates its discovery,
call-state, contact and routing entities automatically. Its `auto_answer`, DND,
audio numbers and extra diagnostic controls remain explicit optional platform
entries. The maintained device packages supply those entries and their layout.
Move discovery-entity customizations under `voip_stack.ha_integration` instead
of declaring duplicate primary text/text-sensor entities.

## Optional SIP video

One encoded video codec is compiled into each firmware:

```yaml
voip_stack:
  video:
    codec: jpeg
    camera_id: esp32_cam
    width: 640
    height: 480
    framerate: 10
    rtp_port: 40002
```

`camera_id` references an existing native `esp32_camera` component configured
to produce JPEG. Set the video dimensions to the camera resolution and keep
`framerate` within its configured `max_framerate`. This sends the camera's
images using static RTP/JPEG payload type 26; it does not resize the images or
add a video display to an S3 board.

The adapter requests individual images from the existing main loop. It waits
until camera listener callbacks have completed before requesting another frame,
because ESPHome clears one-shot requests after those callbacks. It does not
start or stop the shared web/API camera streams, allocate another camera frame
buffer or create a capture task. Stopping a call therefore leaves other camera
consumers running.

The camera ID/codegen correction and the lost-request diagnosis came from
[@jayfan0's PR #6](https://github.com/n-IA-hane/esphome-voip-stack/pull/6).
The local implementation preserves separate ownership of web streams. Host
tests exercise that behavior and native ESP32-S3 camera YAML generation; they
do not replace a real-device video retest.

Encoded camera components, including the maintained P4 profiles, continue to
use `source: <encoded_source_id>` instead of `camera_id`. The two input choices
are mutually exclusive.

An H.264 build instead declares `codec: h264` with an encoded `source` and/or
`sink`; its offer payload type defaults to dynamic PT 103. Codec-specific RTP
code and camera adapters are compile-time gated, so an audio-only or JPEG
firmware does not link the H.264 path.

## Resource notes

- Mic ring buffer and TX chunk are allocated only when a mic path is configured.
- No speaker ring, speaker task or AEC reference buffer exists in
  `voip_stack`.
- Incoming audio is written directly to the configured ESPHome speaker.
- `buffers_in_psram: true` affects only VoIP-owned staging buffers.
- `signaling_buffers_in_psram: true` stores retained SIP/SDP transaction
  payloads in PSRAM. Timers, locks, socket state and realtime media remain in
  internal RAM. This option requires the ESPHome `psram` component.
- `task_stacks_in_psram: true` applies to signaling and media transport tasks
  where supported by the transport.
- `audio_task_stacks_in_psram` independently controls the realtime
  `voip_tx`/`voip_rx` stacks and defaults to `false`.

## Native ESPHome audio examples

Intercom supplies separate maintained native-audio examples for
[full-duplex](https://github.com/n-IA-hane/esphome-intercom/blob/main/yamls/voip-only/esphome-native/generic-s3-voip-esphome-native-full-duplex.yaml),
[microphone-only](https://github.com/n-IA-hane/esphome-intercom/blob/main/yamls/voip-only/esphome-native/generic-s3-voip-esphome-native-mic-only.yaml)
and [speaker-only](https://github.com/n-IA-hane/esphome-intercom/blob/main/yamls/voip-only/esphome-native/generic-s3-voip-esphome-native-speaker-only.yaml)
phones. They bind directly to ESPHome `i2s_audio` components. The generic
dual-bus AEC example is a separate Audio Stack configuration.

## Protocol and security boundaries

- Optional PBX accounts use REGISTER and SIP Digest over their existing UDP or TCP signaling flow.
- Registered-line admission uses the existing account and signaling flow.
  Direct incoming calls require their explicit configuration; busy/DND and SDP
  validation still apply.
- SIP is UDP/TCP without TLS and RTP is plaintext UDP without SRTP. Use a
  trusted LAN/VPN or enforce admission at a firewall/SBC boundary.
- In-dialog re-INVITE (including hold or codec renegotiation) receives `488`
  without replacing the established dialog. Existing media and a later BYE
  continue on the original session.
