// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#include "esphome/core/defines.h"

#if defined(USE_ESP32) && defined(USE_ESPHOME_VOIP_SIP_TRANSPORT)

#include "transport.h"
#include "rtp_audio_payloads.h"
#include "sip_sdp_facts.h"
#ifdef USE_ESPHOME_VOIP_DTMF
#include "rtp_dtmf.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#endif
#include "pcm_receive_converter.h"
#include "sip_signaling_string.h"
#ifdef USE_ESPHOME_VOIP_REGISTRATION
#include "sip_registration.h"
#include "sip_account_view.h"
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
#include "sip_mwi.h"
#endif
#endif
#ifdef USE_ESPHOME_VOIP_STACK_OPUS
#include "opus_rtp_codec.h"
#endif
#ifdef USE_ESPHOME_VOIP_STACK_G722
#include "g722_rtp_codec.h"
#endif
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
#include "video_rtp.h"
#include "video_payload_contract.h"
#endif

#include "esphome/core/helpers.h"

#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lwip/sockets.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <string>
#include <vector>
#include <utility>
#ifdef USE_VOIP_HA_AUTO_REGISTER
#include "esphome/core/hal.h"
#include <esp_heap_caps.h>
#include <new>
#endif

namespace esphome {
namespace voip_stack {

struct SipStartLine;
enum class SipClientMethod;

class SipTransport : public SipPhoneTransport {
 public:
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  // Video SDP parsing is compiled only behind voip_stack.video. Keep the
  // additional stack in PSRAM with the existing task_stacks_in_psram policy.
  static constexpr uint32_t kSipTaskStackBytes = 12288;
#else
  static constexpr uint32_t kSipTaskStackBytes = 8192;
#endif
  static constexpr uint32_t kRtpTaskStackBytes = 8192;
  static constexpr uint8_t kSipTaskPriority = 4;
  static constexpr uint8_t kRtpTaskPriority = 9;
  static constexpr int kRtpSocketRxBufferBytes = 65536;

  // Embedded FreeRTOS task control blocks must never follow malloc into PSRAM.
  static void *operator new(size_t size) noexcept;
  static void operator delete(void *ptr) noexcept;

  SipTransport(uint16_t sip_port, uint16_t rtp_port, size_t udp_max_payload, const std::string &remote_host,
               bool task_stacks_in_psram);
  ~SipTransport() override;

  void set_accept_direct_calls(bool enabled) { this->accept_direct_calls_ = enabled; }
#ifdef USE_ESPHOME_VOIP_DISTINCTIVE_RINGTONES
  void set_distinctive_ringtones(SipRingtoneTable table) { this->ringtones_ = table; }
#endif
  void set_calling_timeout(uint32_t milliseconds) { this->calling_timeout_ms_ = milliseconds; }
  bool initialized() const {
#ifdef USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
    if (!this->sip_rx_scratch_.initialized()) return false;
#endif
#ifdef USE_ESPHOME_VOIP_REGISTRATION
    return this->registration_.initialized();
#else
    return true;
#endif
  }
  bool start() override;
#ifdef USE_ESPHOME_VOIP_PAGING
  void set_paging_auto_answer_peers(const std::vector<std::string> &peers);
#endif
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  void initialize_registration();
#ifdef USE_ESPHOME_VOIP_MWI
  using MessageWaitingCallback = void (*)(void *, SipTransport *, size_t);
  void set_message_waiting_callback(MessageWaitingCallback callback) { this->message_waiting_callback_ = callback; }
  bool get_message_waiting(const std::string &, MessageWaitingState *, const std::string &preferred = "");
  bool has_waiting_messages(const std::string &id = "");
  bool copy_message_waiting_slot(size_t index, MessageWaitingState *state);
#endif
#ifdef USE_ESPHOME_VOIP_BLF
  using BlfCallback = void (*)(void *, SipTransport *, size_t);
  bool configure_blf(uint8_t capacity, BlfCallback callback);
  bool set_blf_watches(const std::vector<BlfWatchConfig> &watches);
  bool get_blf_state(std::string_view, BlfStatus *, std::string_view account = {});
  bool get_blf_info(std::string_view, BlfStateInfo *, std::string_view account = {});
  bool copy_blf_slot(size_t, BlfStateInfo *);
#endif
  void set_registration_keepalive_interval(uint32_t milliseconds) { this->registration_.set_keepalive_interval(milliseconds); }
  using AccountCommit = bool (*)(void *, const std::string &, const SipAccountConfig *);
  bool set_account(const SipAccountConfig &config, AccountCommit commit = nullptr, void *context = nullptr);
  bool remove_account(const std::string &id, AccountCommit commit = nullptr, void *context = nullptr,
                      bool allow_missing = false);
  bool register_account(const std::string &id, bool enabled);
  bool is_registered(const std::string &id);
  size_t get_account_summaries(SipAccountSummaries &out, SipAccountRegistrars *registrars = nullptr) const;
  bool get_account_snapshot(const std::string &id, SipAccountSnapshot *out);
  bool prepare_account_line(const std::string &id, std::string *host, uint16_t *port, bool *tcp);
  std::string registration_account_domain(const std::string &id) {
    LockGuard lock(this->dialog_mutex_);
    const int index = this->registration_.find(id);
    return index >= 0 ? this->registration_.account(index).config.domain : std::string();
  }
  std::string registration_account_username(const std::string &id) {
    LockGuard lock(this->dialog_mutex_);
    const int index = this->registration_.find(id);
    return index >= 0 ? this->registration_.account(index).config.username : std::string();
  }
#if defined(USE_VOIP_HA_AUTO_REGISTER) && defined(USE_ESPHOME_VOIP_DIRECTORY)
  bool same_registrar(const std::string &first, const std::string &second) const {
    LockGuard lock(this->dialog_mutex_);
    const int a = this->registration_.find(first), b = this->registration_.find(second);
    if (a < 0 || b < 0) return false;
    const auto &left = this->registration_.account(a).config;
    const auto &right = this->registration_.account(b).config;
    return left.registrar == right.registrar && left.port == right.port && left.domain == right.domain;
  }
#endif
  void clear_account_line();
  using RegistrationCallback = void (*)(void *, const std::string &, RegistrationState, uint16_t);
  using RegistrationWakeCallback = void (*)(void *, SipTransport *);
  void set_registration_callback(RegistrationCallback cb, void *ctx, RegistrationWakeCallback wake) {
    this->registration_callback_ = cb; this->registration_context_ = ctx; this->registration_wake_callback_ = wake;
  }
  void wake_registration_from_main_loop() {
    if (!this->running_.load(std::memory_order_acquire) || this->transport_stopping_.load(std::memory_order_acquire)) return;
#ifdef USE_VOIP_HA_AUTO_REGISTER
    {
      LockGuard lock(this->dialog_mutex_);
      this->pump_managed_account_(millis());
    }
#endif
    this->wake_sip_task_();
  }
#endif
  void stop() override;
  void disconnect() override;
  bool is_connected() const override;
  void send_audio_frame(const uint8_t *pcm, size_t bytes) override;
  TransportAudioTxContext audio_tx_frame_context(const AudioFormat &format) override;
  void send_audio_frame(const uint8_t *pcm, size_t bytes, const TransportAudioTxContext &context) override;
#ifdef USE_ESPHOME_VOIP_DTMF
  bool can_send_dtmf() const override;
  bool send_dtmf(char digit, uint16_t duration_ms = 160) override;
#ifdef USE_ESPHOME_VOIP_DTMF_EVENTS
  uint32_t dtmf_generation() const override { return this->dtmf_generation_.load(std::memory_order_acquire); }
#endif
#endif
#if defined(USE_ESPHOME_VOIP_STACK_OPUS) || defined(USE_ESPHOME_VOIP_STACK_G722)
  size_t decode_audio_payload(const uint8_t *payload, size_t payload_bytes,
                              const AudioFormat &format, uint8_t *pcm,
                              size_t pcm_capacity) override;
#endif
  void reset_audio_decoder() override;
  size_t convert_received_pcm(const AudioFormat &source, const uint8_t *pcm, size_t bytes,
                              uint8_t *output, size_t capacity) override;
  bool send_invite(const std::string &call_id,
                   const std::string &caller_route,
                   const std::string &caller_name,
                   const std::string &dest_route,
                   const std::string &dest_name) override;
  bool send_ringing(const std::string &call_id) override;
  bool send_answer(const std::string &call_id,
                   const AudioFormat &caller_to_dest_format,
                   const AudioFormat &dest_to_caller_format) override;
  void set_connected_identity(const std::string &route,
                              const std::string &name) override;
  bool send_cancel(const std::string &call_id) override;
  bool send_bye(const std::string &call_id) override;
  bool send_final_response(const std::string &call_id,
                           uint16_t status,
                           const std::string &reason) override;
  const char *transport_name() const override { return "sip"; }
  bool prepare_media_path() override;
  bool commit_media_path() override;
  void abort_media_path() override;
  bool start_audio_path() override;
#ifdef USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG
  void configure_startup_trace(bool enabled, bool prefer_psram) override;
  void dump_startup_trace() override;
#endif
  void stop_audio_path() override;
  bool originate(const std::string &host, uint16_t port) override;
  void set_remote(const std::string &ip, uint16_t port, uint16_t rtp_port = 0) override;
  void set_sip_signaling_transport(bool tcp) override;
  void set_audio_formats(const AudioFormatList &tx, const AudioFormatList &rx) override;
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  void set_video_endpoints(EncodedVideoSource *source,
                           EncodedVideoSink *sink) override;
  void set_video_config(VideoCodec codec, uint16_t rtp_port,
                        uint8_t offer_payload_type,
                        size_t max_rtp_payload) override;
  void set_outgoing_video_intent(CallVideoIntent intent) override;
  bool request_video_send(bool enabled) override;
#endif
  SipTransportSnapshot snapshot() const override;
#ifdef USE_ESPHOME_VOIP_CONTACT_PHOTO
  bool get_dialog_peer(const std::string &call_id, std::string &uri, std::string &account) const;
#endif
  uint32_t received_audio_packets() const override {
    return this->rtp_rx_packets_.load(std::memory_order_acquire);
  }
  uint16_t last_sip_status_code() const override {
    return this->last_sip_status_code_.load(std::memory_order_acquire);
  }
  bool remote_audio_expected() const override {
    return this->audio_receive_enabled_.load(std::memory_order_acquire) &&
        !this->refer_media_waiting_.load(std::memory_order_acquire);
  }
  bool audio_receive_paused() const override {
    return !this->audio_receive_enabled_.load(std::memory_order_acquire);
  }

 protected:
  enum class SipEvent : uint8_t {
    NONE = 0,
    INVITE,
    ACK,
    CANCEL,
    BYE,
    OPTIONS,
    UPDATE,
    RESPONSE,
  };

  enum class MediaLifecyclePhase : uint8_t {
    IDLE = 0,
    ACTIVE = 1,
    CLEANING = 2,
    SHUTTING_DOWN = 3,
    // Preserve the existing diagnostic values above. PREPARED owns bound
    // resources but has not admitted a packet or activated a codec direction.
    PREPARED = 4,
  };

  struct SipRequestOptions {
    uint32_t cseq_number{0};
    std::string cseq_method;
    std::string branch_override;
    bool remember_transaction{true};
    bool remember_invite_ack{true};
    std::string *formatted_request{nullptr};
    uint32_t *destination_ip{nullptr};
    uint16_t *destination_port{nullptr};
    std::string extra_headers;
    const char *content_type{"application/sdp"};
  };

  static void sip_task_trampoline_(void *param);
  static void rtp_task_trampoline_(void *param);
  void sip_task_();
  void rtp_task_();
  bool bind_udp_(int *fd, uint16_t port, const char *label);
  bool bind_tcp_(int *fd, uint16_t port, const char *label);
  bool parse_remote_(const std::string &host);
  bool send_sip_(const std::string &message, uint32_t ip_v4, uint16_t port);
  bool send_sip_(const SipSignalingString &message, uint32_t ip_v4,
                 uint16_t port);
  bool send_sip_udp_bytes_(const char *data, size_t size, uint32_t ip_v4, uint16_t port);
  void handle_sip_udp_datagram_(char *buf, int n, const sockaddr_in &src);
  bool send_sip_bytes_(const char *data, size_t size, uint32_t ip_v4,
                       uint16_t port);
  bool send_sip_tcp_bytes_(const char *data, size_t size);
  bool send_sip_tcp_record_(const std::string &message, int socket);
  bool send_sip_tcp_record_(const char *data, size_t size, int socket);
  bool send_request_(const std::string &method, const std::string &body = "");
  bool send_request_(const std::string &method, const std::string &body,
                     const SipRequestOptions &options);
  bool send_cancel_unlocked_(const std::string &call_id);
  bool send_bye_unlocked_(const std::string &call_id);
  bool defer_bye_until_uas_ack_locked_();
  bool send_response_(uint16_t status, const char *reason, const std::string &body = "",
                      const std::string &app_reason = "");
  bool send_stateless_response_(const std::string &request, const sockaddr_in &src,
                                uint16_t status, const char *reason,
                                const std::string &app_reason = "",
                                bool cache_transaction = false,
                                int retry_after_seconds = -1,
                                const std::string &body = "",
                                int expires_seconds = -1);
  std::string format_response_(uint16_t status, const char *reason,
                               const std::string &via, const std::string &from,
                               const std::string &to, const std::string &call_id,
                               const std::string &cseq, const std::string &app_reason,
                               const std::string &body, bool add_contact_ua,
                               bool add_to_tag, bool stateless,
                               int retry_after_seconds, int expires_seconds);
  struct SipTcpFlow;
  struct ReferDialog;
  struct ReferDeleter {
    template<typename T> void operator()(T *value) const {
      if (value == nullptr) return;
      value->~T();
      RAMAllocator<T>().deallocate(value, 1);
    }
  };
#ifdef USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG
  enum class StartupEvent : uint8_t { BIND, PREPARE, PREPARED, COMMIT, NOTIFY, VIDEO_BEGIN, VIDEO_END,
                                     COMMITTED, WAKE, RECV, INVITE, ACK, VIDEO_PREPARE, VIDEO_PREPARED, COUNT };
  struct StartupTrace {
    struct Packet { uint32_t us, done_us, timestamp, ssrc; uint16_t sequence; uint8_t pt, phase; };
    std::atomic<uint32_t> events[static_cast<uint8_t>(StartupEvent::COUNT)]{};
    Packet packets[64]{};
    uint8_t count{0};
  };
  std::unique_ptr<StartupTrace, ReferDeleter> startup_trace_;
  void reset_startup_trace_();
  void record_startup_(StartupEvent event);
  uint8_t record_startup_packet_(const uint8_t *data, size_t bytes);
#endif
  class ReferScope;
  struct NegotiatedMedia;
  NegotiatedMedia negotiated_media_() const;
  void commit_negotiated_media_(const NegotiatedMedia &media);
  void exchange_negotiated_media_(NegotiatedMedia &media);
  bool send_invite_unlocked_(const std::string &call_id, const std::string &caller_route,
                             const std::string &caller_name, const std::string &dest_route,
                             const std::string &dest_name);
  void handle_sip_datagram_unlocked_(const char *data, size_t len, const sockaddr_in &src);
  void dispatch_dialog_message_(const std::string &message, const SipStartLine &start, const sockaddr_in &src);
  void handle_dialog_ack_(const std::string &message, const sockaddr_in &src);
  void handle_dialog_bye_(const std::string &message, const sockaddr_in &src);
  void handle_dialog_cancel_(const std::string &message, const sockaddr_in &src);
  void pump_udp_retransmits_unlocked_();
  void swap_negotiation_(ReferDialog &other);
  bool prepare_refer_media_(ReferDialog &other);
  bool handle_refer_(const std::string &message, const sockaddr_in &src);
  void handle_refer_subscribe_(const std::string &message, const sockaddr_in &src);
  void pump_refer_();
  bool next_refer_deadline_(uint32_t now, uint32_t *delay_ms) const;
  void swap_dialog_(ReferDialog &other);
  void notify_refer_(uint32_t refer_cseq, uint16_t status, const char *reason,
                     const char *subscription_reason = nullptr);
  bool end_refer_invite_usage_(bool reporter_available);
  void cancel_refer_();
  void retire_refer_();
  void finish_failed_refer_(uint16_t status, const char *reason);
  void emit_sip_signal_(SipSignal &&signal);

  void handle_sip_datagram_(const char *data, size_t len, const sockaddr_in &src);
  void handle_sip_stream_(int socket, const sockaddr_in &src);
  void handle_options_(const std::string &message, const sockaddr_in &src);
  bool handle_invite_(const std::string &message, const sockaddr_in &src);
  bool handle_reinvite_(const std::string &message, const sockaddr_in &src);
  bool handle_update_(const std::string &message, const sockaddr_in &src);
  bool handle_response_(const std::string &message, const sockaddr_in &src);
  bool accept_invite_response_(const std::string &message, uint32_t src_ip, uint16_t status);
  void finish_control_response_(SipClientMethod method, uint16_t status);
  void emit_dialog_status_(SipSignalType type, uint16_t status, std::string call_id,
                           std::string reason = {}, bool terminal_pending = false);
  void emit_negotiated_media_(SipSignalType type, uint16_t status, bool source_changed = false);
#ifdef USE_ESPHOME_VOIP_EARLY_MEDIA
  bool start_early_audio_(const std::string &message, uint32_t src_ip);
#endif
  bool send_connected_identity_update_();
  std::string build_sdp_capabilities_(uint32_t peer_ip) const;
  std::string build_sdp_offer_();
  // A re-INVITE can pause directions without releasing their codec geometry.
  // This proposal lives on the signaling stack until the final response.
  struct AudioSdpDirection {
    bool send{false};
    bool receive{false};
    bool zero_connection{false};
    bool video_zero_connection{false};
  };
  std::string build_sdp_answer_(
#ifdef USE_ESPHOME_VOIP_DTMF
      const DtmfConfig *dtmf_proposal = nullptr,
#endif
      const AudioSdpDirection *audio_direction = nullptr) const;
  std::string build_negotiated_sdp_answer_(const NegotiatedMedia &media, uint32_t version) const;
  std::string wrap_sdp_envelope_version_(const std::string &local_ip, const std::string &payloads,
                                        const std::string &maps,
                                        const AudioSdpFacts &facts, uint8_t ptime, const char *direction,
                                        const AudioSdpEnvelope &envelope) const;
  std::string wrap_sdp_envelope_(const std::string &local_ip, const std::string &payloads,
                                 const std::string &maps,
                                 const AudioSdpFacts &facts, uint8_t ptime,
                                 const char *direction = "sendrecv") const;
  bool learn_remote_rtp_from_sdp_(const std::string &sdp,
                                  uint32_t default_ip,
                                  bool remote_is_answer = false
#ifdef USE_ESPHOME_VOIP_DTMF
                                  , DtmfConfig *dtmf_proposal = nullptr
#endif
                                  , AudioSdpDirection *audio_direction = nullptr);
  void capture_remote_media_shape_(const std::string &sdp);
  struct RemoteMediaShape;
  RemoteMediaShape parse_remote_media_shape_(const std::string &sdp) const;
  bool parse_remote_media_(const std::string &sdp, uint32_t default_ip, bool remote_is_answer,
                            const NegotiatedMedia &retained, NegotiatedMedia *media,
                            bool retained_call = false) const;
  std::string rejected_media_answer_(const std::string &media_line) const;
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  bool learn_remote_video_from_sdp_(const std::string &sdp,
                                    uint32_t default_ip,
                                    bool remote_is_answer,
                                    bool *zero_connection = nullptr);
  std::string append_video_sdp_(const std::string &sdp,
                                const std::string &local_ip,
                                bool answer, bool capabilities = false) const;
  std::string append_negotiated_video_sdp_(const std::string &sdp, const std::string &local_ip,
                                          bool answer, bool capabilities, const NegotiatedMedia &media) const;
  bool parse_remote_video_(const std::string &sdp, uint32_t default_ip, bool remote_is_answer,
                            const NegotiatedMedia &retained, NegotiatedMedia *media,
                            bool allow_zero_connection) const;
  VideoCapability local_video_send_capability_() const;
  VideoCapability local_video_receive_capability_() const;
  VideoCapability local_video_direction_capability_(
      const VideoCapability &negotiated, bool send) const;
  bool prepare_video_session_locked_();
  bool prepare_video_session_locked_(const NegotiatedMedia &media);
  void reset_video_negotiation_();
  bool send_video_direction_reinvite_unlocked_(bool enabled,
                                                bool retry = false, bool imageattr_fallback = false);
  bool handle_video_direction_response_(const std::string &message,
                                        const sockaddr_in &src,
                                        uint16_t status,
                                        uint32_t response_cseq);
  void pump_video_direction_transaction_();
  std::string build_video_direction_offer_(bool enabled,
                                            uint32_t session_version) const;
  bool apply_video_direction_answer_(const std::string &sdp,
                                     uint32_t default_ip,
                                     bool *accepted_send);
  bool replay_completed_video_direction_ack_(
      const std::string &response, const sockaddr_in &src);
#endif
  bool local_ip_for_peer_(uint32_t peer_ip_v4, std::string *out) const;
  void clear_udp_transactions_();
  void remember_udp_transaction_(const std::string &method, const std::string &message,
                                 uint32_t ip_v4, uint16_t port);
  void defer_udp_provisional_response_(const std::string &response,
                                       uint32_t ip_v4, uint16_t port);
  void pump_udp_retransmits_();
  void clear_invite_transaction_();
  void clear_bye_transaction_();
  void reset_rtp_latch_();
  void open_media_session_();
  void close_media_session_();
  void request_tcp_client_close_();
  void close_tcp_client_from_sip_task_();
  void handle_tcp_peer_loss_(SipTcpFlow *flow = nullptr, uint32_t expired_deadline = 0);
  bool close_tcp_dialog_();
  void close_tcp_flow_(SipTcpFlow &flow);
  void prepare_tcp_flow_(SipTcpFlow &flow);
  void promote_tcp_flow_(SipTcpFlow &flow);
  void fail_tcp_flow_(SipTcpFlow &flow, int error);
  SipTcpFlow *tcp_flow_for_socket_(int socket);
  bool write_sip_tcp_record_(const char *data, size_t size, size_t *offset, int socket);
  bool flush_tcp_tx_locked_(SipTcpFlow &flow);
  bool pump_tcp_tx_(SipTcpFlow &flow, bool writable);
  void release_refer_dialog_();
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  std::array<SipTcpFlow *, 3 + SipRegistration::CAPACITY> signaling_flows_();
  bool park_inbound_tcp_(int socket, const sockaddr_in &source);
  bool claim_inbound_tcp_(int socket);
  bool reclaim_idle_inbound_tcp_(SipTcpFlow &flow);
  void accept_tcp_client_(int client, const sockaddr_in &src);
#endif
  bool dispatch_is_udp_() const {
#ifdef USE_ESPHOME_VOIP_REGISTRATION
    return this->dispatch_socket_ == -1;
#else
    return !this->remote_sip_tcp_.load(std::memory_order_acquire);
#endif
  }
  void wake_sip_task_();
  void wake_rtp_task_();
  bool prepare_media_path_locked_();
  bool commit_media_path_locked_();
  void terminate_dialog_after_media_commit_failure_();
  void request_audio_path_stop_locked_();
  void finish_audio_path_stop_();
  void reset_dialog_();
  void reset_dialog_media_locked_();
  bool terminal_transaction_pending_locked_() const;
  void retire_completed_invite_ack_(uint16_t status, const char *reason = "");
  bool replay_completed_response_(const std::string &request, const sockaddr_in &src,
                                  const std::string &method, bool incoming_udp);
  void remember_completed_response_(const std::string &request, uint32_t peer_ip_v4,
                                    uint16_t peer_port, const std::string &method,
                                    const std::string &response, bool header_block = false);
  uint16_t acknowledge_completed_invite_(const std::string &request,
                                         const sockaddr_in &src,
                                         bool *terminate_after_ack);
  bool replay_completed_invite_ack_(const std::string &response, const sockaddr_in &src, bool incoming_udp);
  void remember_completed_invite_ack_(const std::string &request, uint32_t target_ip_v4,
                                      uint16_t target_port);
  bool reject_if_stale_dialog_(const std::string &request, const sockaddr_in &src,
                               const char *method_name);
  void mark_sip_event_(SipEvent event, uint16_t status = 0);
  static SipEvent sip_event_from_method_(const std::string &method);
  static const char *sip_event_name_(SipEvent event);
  void set_media_config_(const AudioFormat &tx, const AudioFormat &rx,
                         uint8_t tx_payload_type, uint8_t rx_payload_type,
                         const RtpAudioPayloads *rx_payloads = nullptr);
  void commit_audio_config_(const AudioFormat &tx, const AudioFormat &rx,
                             uint8_t tx_payload_type, uint8_t rx_payload_type,
                             const RtpAudioPayloads *rx_payloads, bool send, bool receive);
  void get_media_config_(AudioFormat *tx, AudioFormat *rx,
                         uint8_t *tx_payload_type, uint8_t *rx_payload_type,
                         RtpAudioPayloads *rx_payloads = nullptr) const;
  bool received_audio_format_(uint8_t pt, AudioFormat *format,
                               const uint8_t *payload = nullptr, size_t payload_bytes = 0) const;

  struct UdpTransaction {
    SipSignalingString request;
    uint32_t ip_v4{0};
    uint16_t port{0};
    uint32_t next_ms{0};
    uint32_t deadline_ms{0};
    uint16_t interval_ms{500};
    uint8_t retries{0};
    // Despite the historical type name, reliable transports use the same
    // record for their response deadline; only UDP retransmits the request.
    bool udp{true};
    bool completed{false};
    // Timer B belongs to Calling. Once a provisional INVITE response has
    // arrived, the application owns the ringing/cancellation deadline.
    bool proceeding{false};
    void clear() {
      this->request.clear();
      this->ip_v4 = 0;
      this->port = 0;
      this->next_ms = 0;
      this->deadline_ms = 0;
      this->interval_ms = 500;
      this->retries = 0;
      this->udp = true;
      this->completed = false;
      this->proceeding = false;
    }
    bool empty() const { return this->request.empty(); }
  };

  bool send_invite_error_ack_(const std::string &response, const UdpTransaction &transaction,
                              bool remember_ack, std::string *formatted_request);
  bool send_invite_transaction_request_(const char *method, const std::string &response,
                                        const UdpTransaction &transaction, bool remember_ack,
                                        std::string *formatted_request);

  struct DeferredUdpResponse {
    SipSignalingString response;
    uint32_t ip_v4{0};
    uint16_t port{0};
    uint32_t next_ms{0};
    uint32_t deadline_ms{0};
    uint16_t interval_ms{20};
    uint8_t retries{0};
    void clear() {
      this->response.clear();
      this->ip_v4 = 0;
      this->port = 0;
      this->next_ms = 0;
      this->deadline_ms = 0;
      this->interval_ms = 20;
      this->retries = 0;
    }
    bool empty() const { return this->response.empty(); }
  };

  struct CompletedServerTransaction {
    std::string method;
    std::string call_id;
    std::string branch;
    std::string from_tag;
    std::string to_tag;
    SipSignalingString response;
    uint32_t cseq{0};
    uint32_t peer_ip_v4{0};
    uint16_t peer_port{0};
    uint16_t status{0};
    uint32_t completed_ms{0};
    uint32_t next_retransmit_ms{0};
    uint32_t deadline_ms{0};
    uint16_t retransmit_interval_ms{500};
    uint8_t retransmits{0};
    bool udp{false};
    bool awaiting_ack{false};
    void clear() {
      this->method.clear();
      this->call_id.clear();
      this->branch.clear();
      this->from_tag.clear();
      this->to_tag.clear();
      this->response.clear();
      this->cseq = 0;
      this->peer_ip_v4 = 0;
      this->peer_port = 0;
      this->status = 0;
      this->completed_ms = 0;
      this->next_retransmit_ms = 0;
      this->deadline_ms = 0;
      this->retransmit_interval_ms = 500;
      this->retransmits = 0;
      this->udp = false;
      this->awaiting_ack = false;
    }
    bool empty() const { return this->response.empty(); }
  };

  struct CompletedInviteClientTransaction {
    std::string call_id;
    std::string branch;
    SipSignalingString ack;
    // Additional confirmed forks are ended here, without a media/call owner.
    // Allocate records only when a proxy actually forks this transaction.
    struct RejectedDialog {
      std::string remote_tag, invite_branch;
      uint32_t response_ip_v4{0}, expires_ms{0};
      uint16_t response_port{0};
      SipSignalingString ack;
      uint32_t ack_ip_v4{0};
      uint16_t ack_port{0};
      UdpTransaction bye;
      int tcp_socket{-1};
    };
    std::vector<RejectedDialog> rejected;
    uint16_t response_port{0};
    int response_socket{-1};
    uint32_t accept_forks_until_ms{0};
    uint32_t forced_next_hop_ip{0};
    uint16_t forced_next_hop_port{0};
    uint32_t cseq{0};
    uint32_t response_ip_v4{0};
    uint32_t ack_ip_v4{0};
    uint16_t ack_port{0};
    uint32_t completed_ms{0};
    bool udp{true};
    void clear() {
      this->call_id.clear();
      this->branch.clear();
      this->ack.clear();
      this->rejected.clear();
      this->response_port = 0;
      this->response_socket = -1;
      this->accept_forks_until_ms = 0;
      this->forced_next_hop_ip = 0;
      this->forced_next_hop_port = 0;
      this->cseq = 0;
      this->response_ip_v4 = 0;
      this->ack_ip_v4 = 0;
      this->ack_port = 0;
      this->completed_ms = 0;
      this->udp = true;
    }
    bool empty() const { return this->ack.empty(); }
  };

#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  struct PendingVideoDirectionInvite {
    UdpTransaction transaction;
    std::string branch;
    SipSignalingString offered_sdp;
    AudioFormatList offered_tx;
    RtpAudioPayloads offered_rx;
    uint8_t offered_dtmf_clocks{0};
#ifdef USE_ESPHOME_VOIP_DTMF
    DtmfPayloads offered_dtmf;
#endif
    uint32_t cseq{0};
    uint32_t session_version{0};
    uint32_t response_deadline_ms{0};
    uint32_t retry_at_ms{0};
    bool target_send{false};
    bool previous_send{false};
    bool waiting_retry{false};
    uint8_t retry_count{0};

    void clear() {
      this->transaction.clear();
      this->branch.clear();
      this->offered_sdp.clear();
      this->offered_tx.count = 0;
      this->offered_rx.count = 0;
      this->offered_dtmf_clocks = 0;
#ifdef USE_ESPHOME_VOIP_DTMF
      this->offered_dtmf = {};
#endif
      this->cseq = 0;
      this->session_version = 0;
      this->response_deadline_ms = 0;
      this->retry_at_ms = 0;
      this->target_send = false;
      this->previous_send = false;
      this->waiting_retry = false;
      this->retry_count = 0;
    }
    bool pending() const {
      return this->cseq != 0 || this->waiting_retry;
    }
  };
#endif

  std::unique_ptr<ReferDialog, ReferDeleter> refer_dialog_;
  bool refer_context_active_{false};
  bool refer_retiring_{false};
  // Main-loop view of the SIP owner's original-ended/candidate-pending phase.
  std::atomic<bool> refer_media_waiting_{false};
  uint32_t refer_cseq_{0};
  uint32_t refer_expires_{0};
  SipSignalType refer_signal_type_{SipSignalType::PROTOCOL_ERROR};
  uint16_t refer_status_{0};
  bool refer_signal_pending_{false};
  std::string logical_call_id_;
  std::string logical_wire_id_;
  std::string refer_wire_id_;

  bool accept_direct_calls_{false};
  uint32_t calling_timeout_ms_{0};
  uint16_t sip_port_{5060};
  uint16_t rtp_port_{40000};
  size_t udp_max_payload_{UDP_SAFE_AUDIO_PAYLOAD_BYTES};
  bool task_stacks_in_psram_{false};
  std::atomic<uint32_t> remote_ip_v4_{0};
  std::atomic<uint32_t> remote_rtp_ip_v4_{0};
  std::atomic<uint16_t> remote_sip_port_{5060};
  std::atomic<uint16_t> remote_rtp_port_{0};
  std::atomic<uint16_t> rtp_sequence_{0};
  std::atomic<uint32_t> rtp_timestamp_{0};
  uint32_t rtp_ssrc_{0x49434150};
  // Validation of consumed-frame contexts belongs to the existing RTP clock.
  // Speculative SDP never writes these fields; rtp_socket_mutex_ protects them.
  uint32_t audio_tx_clock_rate_{0}, audio_tx_clock_generation_{0};

  std::string call_id_;
  std::string local_tag_;
  std::string remote_tag_;
  std::string branch_;
  std::string local_uri_;
  std::string local_contact_uri_;
  std::string remote_uri_;
  std::string remote_target_uri_;
  std::string last_invite_via_;
  std::string last_invite_from_;
  std::string last_invite_to_;
  std::string last_invite_cseq_;
  SipSignalingString last_invite_response_;
  uint32_t last_invite_cseq_number_{0};
  uint32_t remote_dialog_cseq_{0};
  uint32_t last_invite_peer_ip_v4_{0};
#ifdef USE_ESPHOME_VOIP_DISTINCTIVE_RINGTONES
  SipRingtoneTable ringtones_;
#endif
#ifdef USE_ESPHOME_VOIP_PAGING
  std::vector<uint32_t> paging_auto_answer_peers_;
#endif
  uint16_t last_invite_peer_port_{0};
  struct SipIdentity {
    std::string route;
    std::string name;
    void clear() {
      std::string{}.swap(this->route);
      std::string{}.swap(this->name);
    }
  } caller_, destination_;
  bool peer_supports_from_change_{false};
  bool connected_identity_sent_{false};
  bool dialog_originated_{false};
  bool delayed_offer_pending_{false};
  bool delayed_offer_reinvite_{false};
  CompletedServerTransaction completed_invite_;
  CompletedServerTransaction completed_control_;
  CompletedInviteClientTransaction completed_invite_client_;
  bool terminate_after_invite_ack_{false};
  // Only the SIP task reads sockets. Share its TCP/UDP receive scratch so
  // nested parsing and logging do not retain 3 KiB of task-local buffers.
#ifdef USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
  struct SipRxScratch {
    using Buffer = std::array<char, 2048>;
    std::unique_ptr<Buffer, ReferDeleter> storage;
    SipRxScratch() {
      auto *memory = RAMAllocator<Buffer>(RAMAllocator<Buffer>::ALLOC_EXTERNAL).allocate(1);
      if (memory != nullptr) this->storage.reset(::new (memory) Buffer{});
    }
    bool initialized() const { return this->storage != nullptr; }
    char *data() { return this->storage == nullptr ? nullptr : this->storage->data(); }
    size_t size() const { return 2048; }
  };
  SipRxScratch sip_rx_scratch_;
#else
  std::array<char, 2048> sip_rx_scratch_{};
#endif
  AudioFormatList offer_tx_formats_{};
  AudioFormatList offer_rx_formats_{};
  RtpAudioPayloads negotiated_rx_payloads_{};
  RtpAudioPayloads local_offered_rx_payloads_{};
  AudioFormatList local_offered_tx_formats_{};
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  PcmReceiveConverter pcm_receive_converter_;
#endif
  std::atomic<bool> audio_send_enabled_{true};
  std::atomic<bool> audio_receive_enabled_{true};
#ifdef USE_ESPHOME_VOIP_EARLY_MEDIA
  // The dialog owns the provisional branch. Only the RTP worker needs the
  // admission gate and the previous port when a different branch answers.
  std::string early_audio_tag_;
  std::atomic<bool> early_audio_running_{false};
  std::atomic<uint16_t> retired_early_port_{0};
#endif
  bool audio_zero_connection_{false};
  std::atomic<bool> audio_receive_reset_pending_{false};
  // One validated RTP source may be reacquired after an actual RX resume.
  // Separate from the downstream jitter/decoder reset notification.
  std::atomic<bool> rtp_source_reacquire_pending_{false};
  AudioFormat selected_tx_format_{DEFAULT_AUDIO_FORMAT};
  AudioFormat selected_rx_format_{DEFAULT_AUDIO_FORMAT};
  uint8_t rtp_tx_payload_type_{96};
  uint8_t rtp_rx_payload_type_{96};
#ifdef USE_ESPHOME_VOIP_DTMF
  DtmfFormat dtmf_tx_format_{}, dtmf_rx_format_{};
  // Stable committed revision. Speculative SDP uses media_proposal_epoch_;
  // rolling back that proposal must not retire an unchanged DTMF event.
  std::atomic<uint32_t> dtmf_generation_{0};
  uint8_t dtmf_offered_clocks_{0};
  DtmfPayloads local_offered_dtmf_;
  struct DtmfRequest { uint32_t epoch; uint16_t duration_ms; uint8_t event; };
  static constexpr size_t kDtmfQueueDepth = 8;
  QueueHandle_t dtmf_queue_{nullptr};
  StaticQueue_t dtmf_queue_storage_{};
  uint8_t dtmf_queue_buffer_[kDtmfQueueDepth * sizeof(DtmfRequest)]{};
  uint32_t rtp_tx_clock_ms_{0}, rtp_tx_clock_timestamp_{0};
  void get_dtmf_config_(DtmfFormat *tx, DtmfFormat *rx, uint32_t *epoch = nullptr) const;
  void set_dtmf_config_(const DtmfFormat &tx, const DtmfFormat &rx);
  bool can_send_dtmf_locked_(const DtmfFormat &format, uint32_t epoch) const;
  static void append_dtmf_sdp_(std::string *payloads, std::string *maps, uint8_t clocks);
  bool send_dtmf_packet_(const DtmfSender::Report &, const DtmfFormat &, uint32_t epoch,
                         uint32_t ssrc, uint16_t *separate_sequence);
  bool handle_dtmf_packet_(const uint8_t *payload, size_t bytes, uint8_t payload_type,
                           uint32_t ssrc, uint32_t timestamp, uint16_t source_port,
                           uint32_t proposal_epoch, DtmfReceiver *receiver);
#endif
  mutable portMUX_TYPE media_config_lock_ = portMUX_INITIALIZER_UNLOCKED;
#ifdef USE_ESPHOME_VOIP_STACK_OPUS
  OpusReceiveConstraints opus_tx_constraints_{};
  OpusReceiveConstraints get_opus_tx_constraints_() const;
  void set_opus_tx_constraints_(const OpusReceiveConstraints &constraints);
  OpusRtpCodec opus_codec_{};
  bool opus_codec_ready_{false};
#endif
#ifdef USE_ESPHOME_VOIP_STACK_G722
  G722RtpCodec g722_codec_{};
  bool g722_codec_ready_{false};
#endif
  // Even values are stable; odd values mean an SDP proposal is being parsed
  // into temporary live fields. Realtime readers compare the epoch before
  // publishing a packet/frame, which avoids both blocking and ABA races.
  std::atomic<uint32_t> media_proposal_epoch_{0};
  // RFC 3264 matches media streams by m-line position. Keep only the bounded
  // original m-lines while answering an offer; media payload buffers remain
  // owned by their dedicated audio/video paths.
  static constexpr size_t kMaxSdpMediaLines = 8;
  struct RemoteMediaShape {
    SipSignalingString lines;
    uint16_t offsets[kMaxSdpMediaLines + 1]{};
    uint8_t count{0};
    int8_t audio_index{-1};
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
    int8_t video_index{-1};
#endif
    bool overflow{false};

    void clear() {
      this->lines.clear();
      this->count = 0;
      this->audio_index = -1;
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
      this->video_index = -1;
#endif
      this->overflow = false;
      this->offsets[0] = 0;
    }
    bool append(const std::string &line) {
      if (this->count >= kMaxSdpMediaLines ||
          this->lines.size() + line.size() > UINT16_MAX) {
        this->overflow = true;
        return false;
      }
      this->lines.append(line.data(), line.size());
      this->offsets[++this->count] = this->lines.size();
      return true;
    }
    bool empty() const { return this->count == 0; }
    std::string line(size_t index) const {
      if (index >= this->count) return {};
      return this->lines.substr(this->offsets[index],
                                this->offsets[index + 1] -
                                    this->offsets[index]);
    }
  } remote_media_shape_;
  // A complete signaling proposal. Runtime tasks, counters, source latches
  // and consumable resume notifications stay with their existing owners.
  struct NegotiatedMedia : SdpAudioMedia {
    RemoteMediaShape shape;
#ifdef USE_ESPHOME_VOIP_DTMF
    DtmfConfig dtmf;
#endif
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
    bool video_offered{false}, video_negotiated{false};
    bool video_send{false}, video_receive{false}, video_zero_connection{false};
    uint32_t video_ip{0}, video_rtcp_ip{0};
    uint16_t video_port{0}, video_rtcp_port{0};
    VideoCapability video;
    VideoPayloadContract video_payloads;
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO_JPEG
    uint8_t imageattr_state{0};
#endif
#endif
  };
  struct SipTcpFlow {
    // Allocated only on TCP backpressure. Bound bytes retained across records;
    // the oldest record owns the deadline, so a busy producer cannot extend it.
    static constexpr size_t TX_PENDING_LIMIT = 8192;
    std::atomic<int> socket{-1};
    std::atomic<uint32_t> peer_ip{0}, target_ip{0};
    std::atomic<uint16_t> target_port{0};
    std::atomic<bool> connect_requested{false}, close_requested{false};
    SipSignalingString rx_buffer, pending;
    SipSignalingString tx_pending;
    size_t tx_offset{0};
    std::atomic<uint32_t> tx_deadline{0};

    void clear_tx() {
      this->tx_pending.clear();
      this->tx_offset = 0;
      this->tx_deadline.store(0, std::memory_order_release);
    }
#ifdef USE_ESPHOME_VOIP_REGISTRATION
    std::atomic<uint32_t> ingress_deadline{0};
    bool received_record{false};
#endif
    int connecting_socket{-1};
    uint32_t connect_deadline{0}, connecting_ip{0};
    uint16_t connecting_port{0};

    void swap(SipTcpFlow &other) {
      auto exchange = [](auto &left, auto &right) {
        right.store(left.exchange(right.load(std::memory_order_acquire), std::memory_order_acq_rel),
                    std::memory_order_release);
      };
      exchange(socket, other.socket);
      exchange(peer_ip, other.peer_ip);
      exchange(target_ip, other.target_ip);
      exchange(target_port, other.target_port);
      exchange(connect_requested, other.connect_requested);
      exchange(close_requested, other.close_requested);
      exchange(tx_deadline, other.tx_deadline);
#ifdef USE_ESPHOME_VOIP_REGISTRATION
      exchange(ingress_deadline, other.ingress_deadline);
#endif
      using std::swap;
#ifdef USE_ESPHOME_VOIP_REGISTRATION
      swap(received_record, other.received_record);
#endif
      swap(rx_buffer, other.rx_buffer);
      swap(pending, other.pending);
      swap(tx_pending, other.tx_pending);
      swap(tx_offset, other.tx_offset);
      swap(connecting_socket, other.connecting_socket);
      swap(connect_deadline, other.connect_deadline);
      swap(connecting_ip, other.connecting_ip);
      swap(connecting_port, other.connecting_port);
    }
  };
  SipTcpFlow tcp_flow_;
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  SipTcpFlow inbound_tcp_flow_;
  SipRegistration registration_;
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
  SipMwi mwi_;
#ifdef USE_ESPHOME_VOIP_BLF
  BlfCallback blf_callback_{nullptr};
  static void registration_blf_notify_(void *, const BlfStateInfo &);
  template<typename Result> bool copy_blf_state_(std::string_view, Result *, std::string_view account = {});
#endif
  static void registration_binding_accepted_(void *, size_t, uint32_t);
  void pump_registration_mwi_(uint32_t now);
  static bool registration_mwi_reply_(void *, const std::string &, uint32_t, uint16_t, bool, int);
#endif
  bool registration_subscriptions_retired_(size_t index) const {
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
    return this->mwi_.account_retired(index);
#else
    (void) index; return true;
#endif
  }
#ifdef USE_ESPHOME_VOIP_MWI
  MessageWaitingCallback message_waiting_callback_{nullptr};
  static void registration_mwi_notify_(void *, const MessageWaitingState &);
#endif
#ifdef USE_VOIP_HA_AUTO_REGISTER
  struct ManagedAccountUpdate {
#ifdef USE_ESP32
    static void *operator new(size_t size, const std::nothrow_t &) noexcept {
#ifdef USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
      return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
      return heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#endif
    }
    static void operator delete(void *pointer) noexcept { heap_caps_free(pointer); }
    static void operator delete(void *pointer, const std::nothrow_t &) noexcept { heap_caps_free(pointer); }
#endif
    SipAccountConfig config;
    AccountCommit commit{nullptr};
    void *context{nullptr};
    uint32_t retiring_revision{0};
    bool removing{false}, retiring{false}, restore_registration{false}, desired{false};
  };
  // Only allocate while a change is pending. A call or an unregister on one
  // line must not suppress, overwrite or delay a change to another identity.
  std::array<std::unique_ptr<ManagedAccountUpdate>, MANAGED_ACCOUNT_LIMIT> managed_updates_{};
  std::atomic<uint16_t> managed_retirement_status_{0};
  bool account_slot_available_(const std::string &id, bool after_removals) const;
  bool queue_managed_account_(const SipAccountConfig &config, bool removing, AccountCommit commit, void *context);
  size_t ready_managed_account_() const;
  void notify_managed_account_main_loop_();
  void pump_managed_account_(uint32_t now);
#endif
  std::array<SipTcpFlow, SipRegistration::CAPACITY> registration_flows_{};
  int active_account_{-1}, next_account_{-1}, dispatch_socket_{-2};
  SipDigest dialog_digest_, dialog_proxy_digest_;
  uint8_t dialog_auth_attempts_{0}, dialog_proxy_auth_attempts_{0};
  std::string authenticated_invite_body_, invite_authorization_;
  int dialog_account_socket_{-1};
  std::array<std::string, 8> dialog_routes_{};
  size_t dialog_route_count_{0};
  RegistrationCallback registration_callback_{nullptr};
  RegistrationWakeCallback registration_wake_callback_{nullptr};
  void *registration_context_{nullptr};
  int registration_flow_index_(const SipTcpFlow *flow) const;
  int registration_socket_index_(int socket) const;
  bool account_in_use_(int index) const;
  void retire_registration_flow_(size_t index);
  bool registration_ingress_(const std::string &message, const sockaddr_in &src, int socket);
  bool retry_authenticated_request_(const std::string &message, const std::string &method, uint16_t status);
  void remember_registration_routes_(const std::string &message, bool reverse);
  static uint32_t registration_resolve_(void *, size_t, const std::string &host);
  void pump_registration_dns_();
  void cancel_registration_dns_();
  void invalidate_registration_dns_(size_t index);
  static std::string registration_hash_(const std::string &algorithm, const std::string &input);
  static bool registration_send_view_(void *, size_t, std::string_view, uint32_t, uint16_t, bool);
  static std::string registration_local_ip_(void *, uint32_t);
  static void registration_notify_(void *, const std::string &, RegistrationState, uint16_t);
#endif
  struct ReferDialog {
#ifdef USE_ESPHOME_VOIP_REGISTRATION
    int active_account_{-1}, dialog_account_socket_{-1};
    SipDigest dialog_digest_, dialog_proxy_digest_;
    uint8_t dialog_auth_attempts_{0}, dialog_proxy_auth_attempts_{0};
    std::string authenticated_invite_body_, invite_authorization_;
    std::array<std::string, 8> dialog_routes_{};
    size_t dialog_route_count_{0};
#endif
    SipTcpFlow tcp_flow_;
    bool remote_sip_tcp_{false};
    std::string owner_call_id, target_uri;
    bool owner_invite_ended{false}, reporter_available{true};
    // REFER action policy, independent of the candidate's SIP transaction state.
    uint32_t attempt_timeout_ms{0}, attempt_deadline_ms{0};
    // A finite renewable event lease is independent of an unlimited attempt.
    uint32_t subscription_interval_ms{0}, subscription_deadline_ms{0};
    bool subscription_notify_pending{false};
    CompletedServerTransaction accepted_refer;
    std::string call_id_, local_tag_, remote_tag_, branch_;
    std::string local_uri_, local_contact_uri_, remote_uri_, remote_target_uri_;
    std::string last_invite_via_, last_invite_from_, last_invite_to_, last_invite_cseq_;
    SipSignalingString last_invite_response_;
    uint32_t last_invite_cseq_number_{0}, remote_dialog_cseq_{0}, last_invite_peer_ip_v4_{0};
    uint16_t last_invite_peer_port_{0};
    SipIdentity caller_, destination_;
    bool dialog_originated_{false}, peer_supports_from_change_{false}, connected_identity_sent_{false};
    bool outgoing_invite_pending_{false}, cancel_requested_{false};
    bool delayed_offer_pending_{false}, delayed_offer_reinvite_{false}, terminate_after_invite_ack_{false};
    uint32_t cseq_{1}, invite_cseq_{1}, sdp_session_id_{0}, sdp_session_version_{0};
    uint32_t remote_ip_v4_{0};
    uint16_t remote_sip_port_{5060};
    CompletedServerTransaction completed_invite_, completed_control_;
    CompletedInviteClientTransaction completed_invite_client_;
    UdpTransaction pending_invite_, pending_cancel_, pending_bye_, pending_update_;
    UdpTransaction pending_notify_, pending_notify_final_;
    NegotiatedMedia media;
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
    CallVideoIntent video_call_intent_{};
#endif
#ifdef USE_ESPHOME_VOIP_DTMF
    uint8_t dtmf_offered_clocks_{0};
    DtmfPayloads local_offered_dtmf_;
#endif
    RtpAudioPayloads local_offered_rx_payloads_;
    AudioFormatList local_offered_tx_formats_;
    };

  struct CompletedRefer {
    CompletedServerTransaction accepted, control;
    CompletedInviteClientTransaction invite;
    uint32_t expires_ms{0};
  };
  std::array<std::unique_ptr<CompletedRefer, ReferDeleter>, 4> completed_refers_{};

  class ReferScope {
   public:
    explicit ReferScope(SipTransport &transport);
    ~ReferScope();
    void commit() { this->committed_ = true; }
   private:
    SipTransport &transport_;
    bool committed_{false};
  };

#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  EncodedVideoSource *video_source_{nullptr};
  EncodedVideoSink *video_sink_{nullptr};
  std::unique_ptr<VideoRtpSession> video_session_;
  VideoCodec video_codec_{VideoCodec::JPEG};
  uint16_t video_rtp_port_{40002};
  uint8_t video_offer_payload_type_{103};
  size_t video_max_rtp_payload_{1200};
  bool video_offered_{false};
  bool video_negotiated_{false};
  bool video_send_enabled_{false};
  bool video_receive_enabled_{false};
  bool video_zero_connection_{false};
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO_JPEG
  enum : uint8_t { IMAGEATTR_PEER = 1, IMAGEATTR_OFFERED = 2,
                   IMAGEATTR_DISABLED = 4, IMAGEATTR_FALLBACK = 8, IMAGEATTR_ACTIVE = 16 };
  uint8_t video_imageattr_state_{0};
#endif
  CallVideoIntent video_call_intent_{}, next_video_call_intent_{};
  std::atomic<bool> video_send_requested_{true};
  uint32_t remote_video_ip_v4_{0};
  uint16_t remote_video_rtp_port_{0};
  uint32_t remote_video_rtcp_ip_v4_{0};
  uint16_t remote_video_rtcp_port_{0};
  VideoCapability negotiated_video_capability_{};
  VideoPayloadContract video_payloads_;
  PendingVideoDirectionInvite pending_video_direction_invite_{};
  CompletedInviteClientTransaction completed_video_direction_invite_{};
  SipSignalingString confirmed_local_sdp_;
#endif
  uint32_t sdp_session_id_{0};
  uint32_t sdp_session_version_{0};
  uint32_t cseq_{1};
  uint32_t invite_cseq_{1};
  UdpTransaction pending_invite_;
  UdpTransaction pending_cancel_;
  UdpTransaction pending_bye_;
  UdpTransaction pending_update_;
  DeferredUdpResponse pending_provisional_response_;

  int sip_socket_{-1};
  // A private loopback datagram socket is part of the SIP select set. It is a
  // self-pipe equivalent for cross-task commands: no polling and no synthetic
  // packet ever enters the real SIP listener.
  int sip_wake_socket_{-1};
  uint16_t sip_wake_port_{0};
  int sip_tcp_listener_socket_{-1};
  mutable Mutex tcp_tx_pending_mutex_;
  mutable Mutex tcp_send_mutex_;
  mutable Mutex dialog_mutex_;
  // The main-loop FSM starts media after deferred SIP signals, while the SIP
  // task can tear it down immediately on CANCEL/BYE. Keep configure/start/stop
  // of the shared audio and optional video children under one lifecycle lock.
  // Lock order, when both are needed, is dialog_mutex_ -> media_lifecycle_mutex_.
  mutable Mutex media_lifecycle_mutex_;
  mutable Mutex rtp_socket_mutex_;
  int rtp_socket_{-1};
  TaskHandle_t sip_task_handle_{nullptr};
  StaticTask_t sip_task_tcb_{};
  StackType_t *sip_task_stack_{nullptr};
  SemaphoreHandle_t sip_task_done_{nullptr};
  StaticSemaphore_t sip_task_done_storage_{};
  TaskHandle_t rtp_task_handle_{nullptr};
  StaticTask_t rtp_task_tcb_{};
  StackType_t *rtp_task_stack_{nullptr};
  // Distinct signals are mandatory: call cleanup completion must never be
  // mistaken for final worker exit during component destruction.
  SemaphoreHandle_t rtp_cleanup_done_{nullptr};
  StaticSemaphore_t rtp_cleanup_done_storage_{};
  SemaphoreHandle_t rtp_task_done_{nullptr};
  StaticSemaphore_t rtp_task_done_storage_{};
  std::atomic<bool> running_{false};
  std::atomic<bool> transport_stopping_{false};
  std::atomic<bool> rtp_running_{false};
  std::atomic<bool> rtp_task_quiesced_{true};
  std::atomic<bool> rtp_task_terminate_{false};
  // Teardown is executed by the already-persistent RTP worker after the
  // call-path run flag is gated off. CLEANING remains visible until every
  // subordinate worker has actually joined, preventing a re-INVITE from
  // resurrecting the same VideoRtpSession concurrently.
  std::atomic<MediaLifecyclePhase> media_lifecycle_phase_{
      MediaLifecyclePhase::IDLE};
  std::atomic<bool> media_active_{false};
  std::atomic<bool> outgoing_invite_pending_{false};
  std::atomic<bool> cancel_requested_{false};
  std::atomic<bool> remote_sip_tcp_{false};
  std::atomic<uint32_t> rtp_tx_packets_{0};
  std::atomic<uint32_t> rtp_rx_packets_{0};
  std::atomic<uint32_t> rtp_rx_datagrams_{0};
  std::atomic<uint32_t> rtp_tx_bytes_{0};
  std::atomic<uint32_t> rtp_rx_bytes_{0};
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO_DEBUG
  uint32_t audio_tx_slow_send_calls_{0};
  uint32_t audio_tx_send_failures_{0};
  uint32_t audio_tx_max_send_us_{0};
  uint32_t audio_tx_last_debug_log_ms_{0};
#endif
  std::atomic<uint16_t> last_sip_status_code_{0};
  std::atomic<uint8_t> last_sip_event_{0};
  std::atomic<uint32_t> latched_rtp_ip_v4_{0};
  std::atomic<uint16_t> latched_rtp_port_{0};
  std::atomic<uint32_t> latched_rtp_ssrc_{0};
  std::atomic<bool> rtp_ssrc_latched_{false};
};

}  // namespace voip_stack
}  // namespace esphome

#endif  // USE_ESP32 && USE_ESPHOME_VOIP_SIP_TRANSPORT
