// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#ifdef USE_ESP32

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "sip_types.h"
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
#include "video.h"
#endif

namespace esphome {
namespace voip_stack {

struct TransportAudioFrame {
  const uint8_t *pcm{nullptr};
  size_t bytes{0};
  uint16_t sequence{0};
  uint32_t timestamp{0};
  bool has_rtp_metadata{false};
  bool source_changed{false};
  uint32_t format_packed{0};
};

struct TransportAudioTxContext {
  AudioFormat format{};
  uint32_t clock_rate{0}, generation{0}, ssrc{0};
  bool valid{false};
};

using TransportAudioCallback = void (*)(void *ctx, const TransportAudioFrame &frame);
using TransportSipSignalCallback = void (*)(void *ctx, SipSignal signal);
using TransportConnectionCallback = void (*)(void *ctx, bool connected);
using TransportAcceptCallback = bool (*)(void *ctx);
using TransportDialogActiveCallback = bool (*)(void *ctx);
using TransportMediaQuiescedCallback = void (*)(void *ctx);
#ifdef USE_ESPHOME_VOIP_DTMF_EVENTS
using TransportDtmfCallback = void (*)(void *, char, uint32_t);
#endif
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
using TransportVideoSendStateCallback =
    void (*)(void *ctx, bool enabled, bool pending);
using TransportVideoActiveStateCallback =
    void (*)(void *ctx, bool active);
#endif

struct SipTransportSnapshot {
  bool running{false};
  bool rtp_running{false};
  bool terminal_transaction_pending{false};
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  bool video_running{false};
  bool video_send_enabled{false};
  bool video_send_requested{false};
  bool video_send_change_pending{false};
  uint32_t video_tx_packets{0};
  uint32_t video_rx_packets{0};
  uint32_t video_tx_access_units{0};
  uint32_t video_rx_access_units{0};
#endif
  uint8_t media_lifecycle_phase{0};
  bool call_active{false};
  bool pending_invite{false};
  bool sip_tcp{false};
  uint32_t remote_ip_v4{0};  // Host byte order, matching parse_remote_().
  uint16_t remote_sip_port{0};
  uint16_t remote_rtp_port{0};
  AudioFormat selected_tx_format{DEFAULT_AUDIO_FORMAT};
  AudioFormat selected_rx_format{DEFAULT_AUDIO_FORMAT};
  uint32_t rtp_tx_packets{0};
  uint32_t rtp_rx_packets{0};
  uint32_t rtp_rx_datagrams{0};
  uint32_t rtp_tx_bytes{0};
  uint32_t rtp_rx_bytes{0};
  uint16_t last_sip_status_code{0};
  const char *last_sip_event{""};
};

/// Abstract SIP phone transport. VoipStack composes one and never touches
/// sockets directly.
///
/// Threading contract:
///   - Implementations may spawn FreeRTOS tasks.
///   - send_audio_frame must be safe from a Core 0 audio-priority task.
///   - Callbacks fire from the transport's own task; handlers must
///     marshal work via ring buffers / atomics and never block.
class SipPhoneTransport {
 public:
  virtual ~SipPhoneTransport() = default;

  /// Idempotent.
  virtual bool start() = 0;
  virtual void stop() = 0;

  /// Drop the current peer session without tearing the transport down.
  /// TCP closes the accepted client; UDP no-op (no per-session state).
  virtual void disconnect() {}

  /// TCP: a client is accepted. UDP: mirrors start()/stop().
  virtual bool is_connected() const = 0;

  /// Best-effort send. Payload is one PCM frame in the negotiated RTP format.
  /// Safe from a high-priority audio task; may drop on backpressure.
  virtual void send_audio_frame(const uint8_t *pcm, size_t bytes) = 0;
  virtual TransportAudioTxContext audio_tx_frame_context(const AudioFormat &format) {
    TransportAudioTxContext context;
    context.format = format;
    context.valid = format.is_valid();
    return context;
  }
  virtual void send_audio_frame(const uint8_t *pcm, size_t bytes, const TransportAudioTxContext &) {
    this->send_audio_frame(pcm, bytes);
  }
  virtual bool can_send_dtmf() const { return false; }
  virtual bool send_dtmf(char digit, uint16_t duration_ms = 160) { (void) digit; (void) duration_ms; return false; }
#ifdef USE_ESPHOME_VOIP_DTMF_EVENTS
  virtual uint32_t dtmf_generation() const { return 0; }
  void set_dtmf_callback(TransportDtmfCallback cb, void *ctx) { this->on_dtmf_ = cb; this->on_dtmf_ctx_ = ctx; }
#endif

  /// Decode one negotiated encoded RTP payload after jitter reordering. A
  /// null payload requests codec packet-loss concealment for one frame.
  virtual size_t decode_audio_payload(const uint8_t *payload,
                                      size_t payload_bytes,
                                      const AudioFormat &format, uint8_t *pcm,
                                      size_t pcm_capacity) {
    (void) payload;
    (void) payload_bytes;
    (void) format;
    (void) pcm;
    (void) pcm_capacity;
    return 0;
  }
  virtual void reset_audio_decoder() {}
  virtual size_t convert_received_pcm(const AudioFormat &, const uint8_t *, size_t,
                                      uint8_t *, size_t) { return 0; }

  /// SIP dialog commands. Return true when the message was committed to the wire.
  virtual bool send_invite(const std::string &call_id,
                           const std::string &caller_route,
                           const std::string &caller_name,
                           const std::string &dest_route,
                           const std::string &dest_name) = 0;
  virtual bool send_ringing(const std::string &call_id) = 0;
  virtual bool send_answer(const std::string &call_id,
                           const AudioFormat &caller_to_dest_format,
                           const AudioFormat &dest_to_caller_format) = 0;
  /// Set the local identity reported after an inbound dialog is answered.
  /// Signaling transports that support RFC 4916 can publish this identity in
  /// a mid-dialog request without changing their reachable Contact URI.
  virtual void set_connected_identity(const std::string &route,
                                      const std::string &name) {
    (void) route;
    (void) name;
  }
  virtual bool send_cancel(const std::string &call_id) = 0;
  virtual bool send_bye(const std::string &call_id) = 0;
  virtual bool send_final_response(const std::string &call_id,
                                   uint16_t status,
                                   const std::string &reason) = 0;

  /// Used in dump_config / ESP_LOGCONFIG ("tcp", "udp", ...).
  virtual const char *transport_name() const = 0;

  /// Retarget the selected SIP peer. `port` is SIP signaling; `rtp_port`
  /// carries RTP media port until the internal naming is fully collapsed.
  virtual void set_remote(const std::string &ip, uint16_t port, uint16_t rtp_port = 0) {}

  /// SIP-only: select TCP or UDP for SIP signaling. Audio remains RTP/UDP.
  /// Other transports ignore this because their protocol is fixed by type.
  virtual void set_sip_signaling_transport(bool tcp) { (void) tcp; }

  /// Open an outbound leg for an originating call. TCP connects to the
  /// peer; UDP no-op (control_socket_ is already bound, set_remote
  /// retargets sendto).
  virtual bool originate(const std::string &host, uint16_t port) { return true; }

  /// Publish local media capabilities for SIP/SDP offer/answer negotiation.
  virtual void set_audio_formats(const AudioFormatList &tx, const AudioFormatList &rx) {
    (void) tx;
    (void) rx;
  }
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  virtual void set_video_endpoints(EncodedVideoSource *source,
                                   EncodedVideoSink *sink) {
    (void) source;
    (void) sink;
  }
  virtual void set_video_config(VideoCodec codec, uint16_t rtp_port,
                                uint8_t offer_payload_type,
                                size_t max_rtp_payload) {
    (void) codec;
    (void) rtp_port;
    (void) offer_payload_type;
    (void) max_rtp_payload;
  }
  /// Request an in-dialog video activation or direction update. The SIP
  /// transport remains the single owner of the INVITE transaction and media commit.
  virtual void set_outgoing_video_intent(CallVideoIntent intent) = 0;
  virtual bool request_video_send(bool enabled) {
    (void) enabled;
    return false;
  }
#endif

  /// Reserve/bind negotiated media without admitting RTP. A UAS uses this
  /// before serialising its SDP answer.
  virtual bool prepare_media_path() { return true; }
  /// Admit media only after the final SIP answer has reached the wire.
  virtual bool commit_media_path() { return this->start_audio_path(); }
  /// Cancel a prepared path through the normal event-driven teardown owner.
  virtual void abort_media_path() { this->stop_audio_path(); }
  /// Compatibility one-shot used by the already-confirmed outgoing call path.
  virtual bool start_audio_path() { return true; }
#ifdef USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG
  virtual void configure_startup_trace(bool enabled, bool prefer_psram) { (void) enabled; (void) prefer_psram; }
  virtual void dump_startup_trace() {}
#endif
  virtual void stop_audio_path() {}

  virtual SipTransportSnapshot snapshot() const { return {}; }
  /// Frequently observed health counters. Transports may override these to
  /// avoid taking the diagnostic snapshot's signaling locks.
  virtual uint32_t received_audio_packets() const { return this->snapshot().rtp_rx_packets; }
  virtual uint16_t last_sip_status_code() const { return this->snapshot().last_sip_status_code; }
  /// An accepted REFER may retain its operation after the original INVITE
  /// ends. SIP setup, rather than the RTP watchdog, owns that waiting period.
  virtual bool remote_audio_expected() const { return true; }
  virtual bool audio_receive_paused() const { return false; }

  // === Callbacks (set by VoipStack before start()) ===

  void set_audio_callback(TransportAudioCallback cb, void *ctx) {
    this->on_audio_frame_ = cb;
    this->on_audio_frame_ctx_ = ctx;
  }

  void set_sip_signal_callback(TransportSipSignalCallback cb, void *ctx) {
    this->on_sip_signal_ = cb;
    this->on_sip_signal_ctx_ = ctx;
  }

  void set_connection_callback(TransportConnectionCallback cb, void *ctx) {
    this->on_connection_change_ = cb;
    this->on_connection_change_ctx_ = ctx;
  }

  void set_accept_callback(TransportAcceptCallback cb, void *ctx) {
    this->should_accept_session_cb_ = cb;
    this->should_accept_session_ctx_ = ctx;
  }

  void set_dialog_active_callback(TransportDialogActiveCallback cb, void *ctx) {
    this->dialog_active_cb_ = cb;
    this->dialog_active_ctx_ = ctx;
  }

  void set_media_quiesced_callback(TransportMediaQuiescedCallback cb,
                                    void *ctx) {
    this->on_media_quiesced_ = cb;
    this->on_media_quiesced_ctx_ = ctx;
  }

#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  void set_video_send_state_callback(TransportVideoSendStateCallback cb,
                                     void *ctx) {
    this->on_video_send_state_ = cb;
    this->on_video_send_state_ctx_ = ctx;
  }

  void set_video_active_state_callback(TransportVideoActiveStateCallback cb,
                                       void *ctx) {
    this->on_video_active_state_ = cb;
    this->on_video_active_state_ctx_ = ctx;
  }
#endif

 protected:
  /// Buffer lifetime = callback duration only.
  void emit_audio_frame_(const uint8_t *pcm, size_t bytes) {
    TransportAudioFrame frame;
    frame.pcm = pcm;
    frame.bytes = bytes;
    if (this->on_audio_frame_ != nullptr) this->on_audio_frame_(this->on_audio_frame_ctx_, frame);
  }

  void emit_audio_frame_(const uint8_t *pcm, size_t bytes, uint16_t sequence,
                         uint32_t timestamp, bool source_changed = false, uint32_t format_packed = 0) {
    TransportAudioFrame frame;
    frame.pcm = pcm;
    frame.bytes = bytes;
    frame.sequence = sequence;
    frame.timestamp = timestamp;
    frame.has_rtp_metadata = true;
    frame.source_changed = source_changed;
    frame.format_packed = format_packed;
    if (this->on_audio_frame_ != nullptr) this->on_audio_frame_(this->on_audio_frame_ctx_, frame);
  }

  void emit_sip_signal_(SipSignal signal) {
    if (this->on_sip_signal_ != nullptr)
      this->on_sip_signal_(this->on_sip_signal_ctx_, std::move(signal));
  }

  /// TCP: per accept/disconnect. UDP: once per start/stop.
  void emit_connection_change_(bool connected) {
    if (this->on_connection_change_ != nullptr) {
      this->on_connection_change_(this->on_connection_change_ctx_, connected);
    }
  }

  /// TCP gate before accept. UDP ignores (no per-session concept).
  bool should_accept_session_() const {
    return this->should_accept_session_cb_ == nullptr ||
           this->should_accept_session_cb_(this->should_accept_session_ctx_);
  }

  bool dialog_active_() const {
    return this->dialog_active_cb_ != nullptr && this->dialog_active_cb_(this->dialog_active_ctx_);
  }

  void emit_media_quiesced_() {
    if (this->on_media_quiesced_ != nullptr)
      this->on_media_quiesced_(this->on_media_quiesced_ctx_);
  }

#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  void emit_video_send_state_(bool enabled, bool pending) {
    if (this->on_video_send_state_ != nullptr) {
      this->on_video_send_state_(this->on_video_send_state_ctx_, enabled,
                                 pending);
    }
  }

  void emit_video_active_state_(bool active) {
    if (this->on_video_active_state_ != nullptr) {
      this->on_video_active_state_(this->on_video_active_state_ctx_, active);
    }
  }
#endif

 private:
  TransportAudioCallback on_audio_frame_{nullptr};
  void *on_audio_frame_ctx_{nullptr};
  TransportSipSignalCallback on_sip_signal_{nullptr};
  void *on_sip_signal_ctx_{nullptr};
  TransportConnectionCallback on_connection_change_{nullptr};
  void *on_connection_change_ctx_{nullptr};
  TransportAcceptCallback should_accept_session_cb_{nullptr};
  void *should_accept_session_ctx_{nullptr};
  TransportDialogActiveCallback dialog_active_cb_{nullptr};
  void *dialog_active_ctx_{nullptr};
#ifdef USE_ESPHOME_VOIP_DTMF_EVENTS
  void emit_dtmf_(char digit, uint32_t generation) { if (this->on_dtmf_ != nullptr) this->on_dtmf_(this->on_dtmf_ctx_, digit, generation); }
  TransportDtmfCallback on_dtmf_{nullptr};
  void *on_dtmf_ctx_{nullptr};
#endif
  TransportMediaQuiescedCallback on_media_quiesced_{nullptr};
  void *on_media_quiesced_ctx_{nullptr};
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  TransportVideoSendStateCallback on_video_send_state_{nullptr};
  void *on_video_send_state_ctx_{nullptr};
  TransportVideoActiveStateCallback on_video_active_state_{nullptr};
  void *on_video_active_state_ctx_{nullptr};
#endif
};

}  // namespace voip_stack
}  // namespace esphome

#endif  // USE_ESP32
