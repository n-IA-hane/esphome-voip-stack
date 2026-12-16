// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#include "sip_transport.h"
#include "sip_message.h"
#include "sip_header_name.h"

#if defined(USE_ESP32) && defined(USE_ESPHOME_VOIP_SIP_TRANSPORT)
#include <algorithm>
#include <cctype>
#include <utility>
#include "esphome/core/hal.h"

namespace esphome {
namespace voip_stack {

SipTransport::ReferScope::ReferScope(SipTransport &transport) : transport_(transport) {
  transport_.media_proposal_epoch_.fetch_add(1);
  transport_.refer_context_active_ = true;
  transport_.swap_dialog_(*transport_.refer_dialog_);
  transport_.swap_negotiation_(*transport_.refer_dialog_);
}

SipTransport::ReferScope::~ReferScope() {
  if (!this->committed_) {
    transport_.swap_negotiation_(*transport_.refer_dialog_);
    transport_.swap_dialog_(*transport_.refer_dialog_);
  }
  transport_.refer_context_active_ = false;
  transport_.media_proposal_epoch_.fetch_add(1);
}

void SipTransport::emit_sip_signal_(SipSignal &&signal) {
  if (this->refer_context_active_) {
    this->refer_signal_type_ = signal.type;
    this->refer_status_ = signal.status_code;
    this->refer_signal_pending_ = true;
    return;
  }
  if (!this->logical_call_id_.empty() && signal.call_id == this->logical_wire_id_)
    signal.call_id = this->logical_call_id_;
  SipPhoneTransport::emit_sip_signal_(std::move(signal));
}

void SipTransport::notify_refer_(uint32_t refer_cseq, uint16_t status, const char *reason,
                                 const char *subscription_reason) {
  if (!this->refer_dialog_ || !this->refer_dialog_->reporter_available) return;
  auto &dialog = *this->refer_dialog_;
  const uint32_t now = millis();
  if (subscription_reason == nullptr && time_reached(now, dialog.subscription_deadline_ms))
    subscription_reason = "timeout";
  const bool terminated = status >= 200 || subscription_reason != nullptr;
  if (!terminated && !dialog.pending_notify_.empty()) {
    // SUBSCRIBE refreshes may overlap the outstanding notification. Coalesce
    // current state in the same owner instead of overwriting its transaction.
    dialog.subscription_notify_pending = true;
    return;
  }
  dialog.subscription_notify_pending = false;
  SipRequestOptions options;
  options.content_type = "message/sipfrag;version=2.0";
  options.extra_headers = "Event: refer;id=" + std::to_string(refer_cseq) + "\r\nSubscription-State: ";
  if (terminated) {
    options.extra_headers += std::string("terminated;reason=") +
        (subscription_reason != nullptr ? subscription_reason : "noresource") + "\r\n";
    dialog.reporter_available = false;
  } else {
    const uint32_t remaining = (dialog.subscription_deadline_ms - now + 999U) / 1000U;
    options.extra_headers += "active;expires=" + std::to_string(remaining) + "\r\n";
  }
  this->send_request_("NOTIFY", "SIP/2.0 " + std::to_string(status) + " " + reason + "\r\n", options);
}

void SipTransport::handle_refer_subscribe_(const std::string &message, const sockaddr_in &src) {
  const std::string event = header_values(message, "Event");
  const size_t separator = event.find(';');
  if (trim_copy(event.substr(0, separator)) != "refer") {
    this->send_stateless_response_(message, src, 489, "Bad Event");
    return;
  }
  if (this->refer_context_active_ || !this->refer_dialog_ || this->refer_retiring_ ||
      !this->refer_dialog_->reporter_available ||
      time_reached(millis(), this->refer_dialog_->subscription_deadline_ms)) {
    this->send_stateless_response_(message, src, 481, "Subscription Does Not Exist");
    return;
  }
  if (this->reject_if_stale_dialog_(message, src, "SUBSCRIBE")) return;
  bool has_id = false;
  for (size_t position = separator; position != std::string::npos;) {
    const size_t end = event.find(';', position + 1);
    const std::string parameter = trim_copy(event.substr(position + 1, end - position - 1));
    const size_t equals = parameter.find('=');
    if (sip_header_name_equal(trim_copy(parameter.substr(0, equals)), "id")) {
      if (has_id || equals == std::string::npos ||
          trim_copy(parameter.substr(equals + 1)) != std::to_string(this->refer_cseq_)) {
        this->send_stateless_response_(message, src, 481, "Subscription Does Not Exist");
        return;
      }
      has_id = true;
    }
    position = end;
  }
  auto &dialog = *this->refer_dialog_;
  uint32_t requested = dialog.subscription_interval_ms / 1000U;
  const std::string expires = header_values(message, "Expires");
  if (!expires.empty() && !parse_decimal_u32(expires, UINT32_MAX, &requested)) {
    this->send_stateless_response_(message, src, 400, "Invalid Expires");
    return;
  }
  const std::string contact = header_value(message, "Contact");
  const std::string refreshed_target = strip_angle_uri(contact);
  if (!contact.empty() && refreshed_target.empty()) {
    this->send_stateless_response_(message, src, 400, "Bad Request");
    return;
  }
  const uint32_t granted = std::min(requested, dialog.subscription_interval_ms / 1000U);
  if (!this->send_stateless_response_(message, src, 200, "OK", "", true, -1, "", granted)) return;
  // SUBSCRIBE is a target refresh. Reuse confirmed-dialog request routing:
  // Contact changes the remote target, never the established Route set.
  if (!refreshed_target.empty()) this->remote_target_uri_ = refreshed_target;
  this->remote_dialog_cseq_ = cseq_number(header_value(message, "CSeq"));
  dialog.subscription_deadline_ms = millis() + granted * 1000U;
  // RFC 3515/6665: refreshing the event lease never changes the referred
  // INVITE's application deadline; Expires: 0 only ends the subscription.
  this->notify_refer_(this->refer_cseq_, 100, "Trying", granted == 0 ? "timeout" : nullptr);
  this->wake_sip_task_();
}

void SipTransport::retire_refer_() {
  if (this->refer_retiring_) return;
  this->refer_retiring_ = true;
  this->refer_expires_ = millis() + SIP_TRANSACTION_TIMEOUT_MS;
}

bool SipTransport::next_refer_deadline_(uint32_t now, uint32_t *delay_ms) const {
  if (!this->refer_dialog_ || delay_ms == nullptr) return false;
  const auto &dialog = *this->refer_dialog_;
  bool pending = false;
  const auto include = [&](uint32_t deadline) {
    const uint32_t remaining = time_reached(now, deadline) ? 0 : deadline - now;
    if (!pending || remaining < *delay_ms) *delay_ms = remaining;
    pending = true;
  };
  if (this->refer_retiring_) include(this->refer_expires_);
  else {
    if (dialog.attempt_timeout_ms != 0) include(dialog.attempt_deadline_ms);
    if (dialog.reporter_available) include(dialog.subscription_deadline_ms);
  }
  return pending;
}

bool SipTransport::end_refer_invite_usage_(bool reporter_available) {
  if (this->refer_context_active_ || !this->refer_dialog_ || this->refer_retiring_ ||
      this->call_id_ != this->refer_dialog_->owner_call_id) return false;
  // REFER's subscription and action outlive the INVITE usage (RFC 3515/5057).
  this->refer_dialog_->owner_invite_ended = true;
  this->refer_dialog_->reporter_available &= reporter_available;
  this->refer_media_waiting_.store(true, std::memory_order_release);
  this->pending_update_.clear();
  this->close_media_session_();
  return true;
}

void SipTransport::cancel_refer_() {
  if (this->refer_context_active_ || !this->refer_dialog_ || this->refer_retiring_) return;
  this->notify_refer_(this->refer_cseq_, 487, "Request Terminated");
  this->retire_refer_();
  ReferScope scope(*this);
  if (this->outgoing_invite_pending_.load()) this->send_cancel_unlocked_(this->call_id_);
  else if (!this->call_id_.empty()) this->send_bye_unlocked_(this->call_id_);
}

void SipTransport::finish_failed_refer_(uint16_t status, const char *reason) {
  this->notify_refer_(this->refer_cseq_, status, reason);
  this->retire_refer_();
  if (this->refer_dialog_->owner_invite_ended && this->call_id_ == this->refer_dialog_->owner_call_id) {
    SipSignal signal;
    signal.type = SipSignalType::BYE;
    signal.call_id = this->call_id_;
    signal.reason = "transfer_failed";
    this->emit_sip_signal_(std::move(signal));
    this->reset_dialog_();
  }
}

bool SipTransport::handle_refer_(const std::string &message, const sockaddr_in &src) {
  if (this->reject_if_stale_dialog_(message, src, "REFER")) return false;
  if (!this->media_active_.load() || this->refer_context_active_ || this->refer_dialog_ || this->completed_invite_.awaiting_ack) {
    this->send_stateless_response_(message, src, 491, "Request Pending");
    return false;
  }
  const std::string raw = header_values(message, "Refer-To");
  const std::string compact = header_values(message, "r");
  if ((!raw.empty() && !compact.empty()) || raw.find('\n') != std::string::npos || compact.find('\n') != std::string::npos) {
    this->send_stateless_response_(message, src, 400, "Bad Request");
    return false;
  }
  const std::string target = name_addr_uri(raw.empty() ? compact : raw);
  uint32_t ip = 0;
  uint16_t port = 0;
  // Unsupported URI schemes and extensions must not turn into a different call.
  if (target.empty()) {
    this->send_stateless_response_(message, src, 400, "Bad Request");
    return false;
  }
  std::string normalized = target;
  std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  bool target_tcp = false;
  bool supported = normalized.rfind("sip:", 0) == 0 && target.find('?') == std::string::npos;
  size_t parameter = normalized.find(';', normalized.rfind('@') == std::string::npos ? 4 : normalized.rfind('@'));
  while (parameter != std::string::npos) {
    const size_t end = normalized.find(';', parameter + 1);
    const std::string value = normalized.substr(parameter + 1, end - parameter - 1);
    if (value.rfind("transport=", 0) == 0) {
      supported &= value == "transport=udp" || value == "transport=tcp";
      target_tcp = value == "transport=tcp";
    } else if (value.rfind("method=", 0) == 0) {
      supported &= value == "method=invite";
    } else if (value.rfind("maddr=", 0) == 0 || value.rfind("ttl=", 0) == 0) {
      supported = false;
    }
    parameter = end;
  }
  bool valid_target = sip_uri_ipv4_target(target, &ip, &port);
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  int candidate_account = -1;
  if (supported && this->active_account_ >= 0) {
    const auto &account = this->registration_.account(this->active_account_);
    const size_t authority_begin = target.find('@', 4);
    const size_t host_begin = authority_begin == std::string::npos ? 4 : authority_begin + 1;
    const size_t authority_end = target.find(';', host_begin);
    const std::string authority = target.substr(host_begin,
        authority_end == std::string::npos ? std::string::npos : authority_end - host_begin);
    const size_t colon = authority.find(':');
    std::string host = authority.substr(0, colon);
    auto lower_host = [](std::string value) {
      std::transform(value.begin(), value.end(), value.begin(),
                     [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return value;
    };
    host = lower_host(host);
    const bool same_host = host == lower_host(account.config.domain) ||
        host == lower_host(account.config.registrar) ||
        (!account.config.proxy.empty() && host == lower_host(account.config.proxy)) ||
        (valid_target && ip == account.target_ip);
    if (same_host && account.target_ip != 0) {
      // Reuse only the referring account's configured authority. An unrelated
      // transfer target must never inherit this account's credentials.
      in_addr address{};
      address.s_addr = htonl(account.target_ip);
      char numeric[16];
      inet_ntoa_r(address, numeric, sizeof(numeric));
      std::string checked = target;
      checked.replace(host_begin, host.size(), numeric);
      valid_target = sip_uri_ipv4_target(checked, &ip, &port);
      const bool same_port = colon == std::string::npos || port == account.config.port || port == account.target_port;
      if (valid_target && same_port) {
        candidate_account = this->active_account_;
        ip = account.target_ip;
        port = account.target_port;
        target_tcp = account.config.tcp;
      }
    }
  }
#endif
  if (!supported || !valid_target) {
    this->send_stateless_response_(message, src, 416, "Unsupported URI Scheme");
    return false;
  }
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  if (this->video_negotiated_) {
    this->send_stateless_response_(message, src, 488, "Not Acceptable Here");
    return false;
  }
#endif
  const std::string user = sip_user_from_header(target);
  if (user.empty()) {
    this->send_stateless_response_(message, src, 400, "Bad Request");
    return false;
  }
  auto *memory = RAMAllocator<ReferDialog>().allocate(1);
  if (memory == nullptr) {
    this->send_stateless_response_(message, src, 503, "Service Unavailable");
    return false;
  }
  std::unique_ptr<ReferDialog, ReferDeleter> candidate(::new (memory) ReferDialog());
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  candidate->video_call_intent_ = this->video_call_intent_;
#endif
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  candidate->active_account_ = candidate_account;
#endif
  candidate->owner_call_id = this->call_id_;
  candidate->target_uri = target;
  candidate->remote_sip_tcp_ = target_tcp;
  candidate->remote_ip_v4_ = ip;
  candidate->remote_sip_port_ = port;
  this->refer_cseq_ = cseq_number(header_value(message, "CSeq"));
  if (!this->send_stateless_response_(message, src, 200, "OK", "", true)) return false;
  candidate->accepted_refer = std::move(this->completed_control_);
  this->remote_dialog_cseq_ = this->refer_cseq_;
  this->refer_wire_id_ = make_token("refer-");
  candidate->attempt_timeout_ms = this->calling_timeout_ms_;
  // RFC 3515 gives the refer event no universal default duration. Cover the
  // finite attempt plus terminal signaling. An unlimited action gets a finite
  // renewable lease based on the existing SIP transaction completion interval.
  const uint64_t lease_ms = static_cast<uint64_t>(this->calling_timeout_ms_) +
      2U * SIP_TRANSACTION_TIMEOUT_MS;
  candidate->subscription_interval_ms = static_cast<uint32_t>(
      std::min<uint64_t>((lease_ms + 999U) / 1000U, INT32_MAX / 1000U)) * 1000U;
  candidate->subscription_deadline_ms = millis() + candidate->subscription_interval_ms;
  this->refer_expires_ = 0;
  this->refer_retiring_ = false;
  this->refer_signal_pending_ = false;
  this->refer_dialog_ = std::move(candidate);
  this->notify_refer_(this->refer_cseq_, 100, "Trying");
  const std::string local_user = sip_user_from_header(this->local_uri_);
  const std::string local_name = sip_display_name_from_header(this->local_uri_, VOIP_STACK_MAX_NAME_LEN);
  bool sent;
  {
    ReferScope scope(*this);
    if (target_tcp
#ifdef USE_ESPHOME_VOIP_REGISTRATION
        && this->active_account_ < 0
#endif
    ) {
      this->tcp_flow_.target_ip.store(ip, std::memory_order_release);
      this->tcp_flow_.target_port.store(port, std::memory_order_release);
      this->tcp_flow_.connect_requested.store(true, std::memory_order_release);
    }
    sent = this->send_invite_unlocked_(this->refer_wire_id_, local_user, local_name, user, user);
  }
  if (!sent) {
    this->notify_refer_(this->refer_cseq_, 503, "Service Unavailable");
    this->retire_refer_();
  } else if (this->refer_dialog_->attempt_timeout_ms != 0) {
    this->refer_dialog_->attempt_deadline_ms = millis() + this->refer_dialog_->attempt_timeout_ms;
  }
  this->wake_sip_task_();
  return true;
}

void SipTransport::swap_dialog_(ReferDialog &other) {
  using std::swap;
#define SWAP_FIELD(field) swap(this->field, other.field)
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  SWAP_FIELD(active_account_); SWAP_FIELD(dialog_account_socket_);
  SWAP_FIELD(dialog_digest_); SWAP_FIELD(dialog_proxy_digest_);
  SWAP_FIELD(dialog_auth_attempts_); SWAP_FIELD(dialog_proxy_auth_attempts_);
  SWAP_FIELD(authenticated_invite_body_); SWAP_FIELD(invite_authorization_);
  SWAP_FIELD(dialog_routes_); SWAP_FIELD(dialog_route_count_);
#endif
  SWAP_FIELD(call_id_); SWAP_FIELD(local_tag_); SWAP_FIELD(remote_tag_); SWAP_FIELD(branch_);
  SWAP_FIELD(local_uri_); SWAP_FIELD(local_contact_uri_); SWAP_FIELD(remote_uri_); SWAP_FIELD(remote_target_uri_);
  SWAP_FIELD(last_invite_via_); SWAP_FIELD(last_invite_from_); SWAP_FIELD(last_invite_to_);
  SWAP_FIELD(last_invite_cseq_); SWAP_FIELD(last_invite_response_); SWAP_FIELD(last_invite_cseq_number_);
  SWAP_FIELD(remote_dialog_cseq_); SWAP_FIELD(last_invite_peer_ip_v4_); SWAP_FIELD(last_invite_peer_port_);
  SWAP_FIELD(caller_); SWAP_FIELD(destination_); SWAP_FIELD(dialog_originated_);
  SWAP_FIELD(peer_supports_from_change_); SWAP_FIELD(connected_identity_sent_);
  SWAP_FIELD(cseq_); SWAP_FIELD(invite_cseq_); SWAP_FIELD(sdp_session_id_); SWAP_FIELD(sdp_session_version_);
  SWAP_FIELD(completed_invite_); SWAP_FIELD(completed_control_); SWAP_FIELD(completed_invite_client_);
  SWAP_FIELD(pending_invite_); SWAP_FIELD(pending_cancel_); SWAP_FIELD(pending_bye_); SWAP_FIELD(pending_update_);
  SWAP_FIELD(delayed_offer_pending_); SWAP_FIELD(delayed_offer_reinvite_); SWAP_FIELD(terminate_after_invite_ack_);
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  SWAP_FIELD(video_call_intent_);
#endif
#undef SWAP_FIELD
  other.remote_sip_tcp_ = this->remote_sip_tcp_.exchange(other.remote_sip_tcp_);
  {
    LockGuard send_lock(this->tcp_send_mutex_);
    LockGuard pending_lock(this->tcp_tx_pending_mutex_);
    this->tcp_flow_.swap(other.tcp_flow_);
  }
  other.remote_ip_v4_ = this->remote_ip_v4_.exchange(other.remote_ip_v4_);
  other.remote_sip_port_ = this->remote_sip_port_.exchange(other.remote_sip_port_);
  other.outgoing_invite_pending_ = this->outgoing_invite_pending_.exchange(other.outgoing_invite_pending_);
  other.cancel_requested_ = this->cancel_requested_.exchange(other.cancel_requested_);
}

void SipTransport::swap_negotiation_(ReferDialog &other) {
  this->exchange_negotiated_media_(other.media);
  // Consumable RX notifications remain with the retained RTP worker.
  // Successful transfer alone resets them through reset_rtp_latch_().
  using std::swap;
#ifdef USE_ESPHOME_VOIP_DTMF
  swap(this->dtmf_offered_clocks_, other.dtmf_offered_clocks_);
  swap(this->local_offered_dtmf_, other.local_offered_dtmf_);
#endif
  swap(this->local_offered_rx_payloads_, other.local_offered_rx_payloads_);
  swap(this->local_offered_tx_formats_, other.local_offered_tx_formats_);
}

bool SipTransport::prepare_refer_media_(ReferDialog &other) {
  AudioFormat tx, rx;
  this->get_media_config_(&tx, &rx, nullptr, nullptr);
  if (!(tx == other.media.tx)) return false;
#ifdef USE_ESPHOME_VOIP_STACK_OPUS
  // Retain the existing REFER codec boundary. Per-packet fallback within one
  // negotiated call does not qualify changing a retained dialog's codec.
  if (rx.codec == AudioCodec::OPUS || other.media.rx.codec == AudioCodec::OPUS)
    return rx == other.media.rx;
#endif
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  if (!rx.is_valid()) return !other.media.rx.is_valid();
  if (!this->pcm_receive_converter_.prepare_additional(
          configured_decoded_receive_formats(other.media.rx_payloads, this->offer_rx_formats_, RTP_AUDIO_RECEIVE_PAYLOAD_BYTES),
                                                       decoded_pcm_format(pcm_playout_format(rx, this->offer_rx_formats_)))) return false;
  other.media.rx = rx;
  return true;
#else
  return rx == other.media.rx;
#endif
}

void SipTransport::pump_refer_() {
  if (this->refer_context_active_) return;
  for (auto &completed : this->completed_refers_) {
    if (completed && time_reached(millis(), completed->expires_ms)) completed.reset();
  }
  if (!this->refer_dialog_) return;
  if (!this->refer_retiring_ && this->refer_dialog_->reporter_available) {
    if (time_reached(millis(), this->refer_dialog_->subscription_deadline_ms))
      this->notify_refer_(this->refer_cseq_, 100, "Trying", "timeout");
    else if (this->refer_dialog_->subscription_notify_pending && this->refer_dialog_->pending_notify_.empty())
      this->notify_refer_(this->refer_cseq_, 100, "Trying");
  }
  {
    ReferScope scope(*this);
    this->pump_udp_retransmits_unlocked_();
  }
  if (!this->refer_retiring_ && this->call_id_ != this->refer_dialog_->owner_call_id) {
    ReferScope scope(*this);
    if (this->outgoing_invite_pending_.load()) this->send_cancel_unlocked_(this->call_id_);
    else if (!this->call_id_.empty()) this->send_bye_unlocked_(this->call_id_);
    this->retire_refer_();
  }
  if (this->refer_signal_pending_ && !this->refer_retiring_) {
    this->refer_signal_pending_ = false;
    const auto type = this->refer_signal_type_;
    if (type == SipSignalType::STATUS_200_OK && !this->call_id_.empty() &&
        (this->media_active_.load() || this->refer_dialog_->owner_invite_ended)) {
      if (!this->prepare_refer_media_(*this->refer_dialog_)) {
        { ReferScope scope(*this); this->send_bye_unlocked_(this->call_id_); }
        this->finish_failed_refer_(488, "Not Acceptable Here");
        return;
      }
      const std::string original = this->call_id_;
      const bool original_ended = this->refer_dialog_->owner_invite_ended;
      this->notify_refer_(this->refer_cseq_, 200, "OK");
      {
        ReferScope scope(*this);
        scope.commit();
      }
      this->open_media_session_();
      this->reset_rtp_latch_();
      this->refer_media_waiting_.store(false, std::memory_order_release);
      if (this->logical_call_id_.empty()) this->logical_call_id_ = original;
      this->logical_wire_id_ = this->call_id_;
      this->refer_wire_id_ = original;
      this->retire_refer_();
      {
        ReferScope scope(*this);
        if (original_ended) this->reset_dialog_();
        else this->send_bye_unlocked_(this->call_id_);
      }
      SipSignal signal;
      signal.type = SipSignalType::CONNECTED_IDENTITY;
      signal.media_source_changed = true;
      signal.call_id = this->call_id_;
      signal.connected_route = this->destination_.route;
      signal.connected_name = this->destination_.name;
      this->emit_sip_signal_(std::move(signal));
    } else if (type == SipSignalType::FINAL_RESPONSE || type == SipSignalType::PROTOCOL_ERROR ||
               type == SipSignalType::MEDIA_INCOMPATIBLE || type == SipSignalType::AUTH_REQUIRED ||
               type == SipSignalType::PROXY_AUTH_REQUIRED) {
      this->finish_failed_refer_(this->refer_status_ >= 300 ? this->refer_status_ : 500,
                                 "Transfer Failed");
    }
  }
  // The application is still IN_CALL while REFER owns a replacement attempt.
  // It shares the configured outgoing policy, not INVITE Timer B. A zero
  // budget survives provisional responses until local hangup or a peer result.
  // Keep the candidate through CANCEL, including ACK+BYE for crossed late 2xx.
  if (!this->refer_retiring_ && this->refer_dialog_->attempt_timeout_ms != 0 &&
      time_reached(millis(), this->refer_dialog_->attempt_deadline_ms)) {
    {
      ReferScope scope(*this);
      if (this->outgoing_invite_pending_.load(std::memory_order_acquire))
        this->send_cancel_unlocked_(this->call_id_);
    }
    this->finish_failed_refer_(408, "Transfer Failed");
  }
  const auto &dialog = *this->refer_dialog_;
  if (this->refer_retiring_ && dialog.call_id_.empty() && dialog.pending_invite_.empty() &&
      dialog.pending_cancel_.empty() && dialog.pending_bye_.empty() &&
      dialog.pending_notify_.empty() && dialog.pending_notify_final_.empty()) {
    // RFC 3261 Timer J is zero on a reliable transport. Once both usages
    // finish, retain only transactions which can still be retransmitted on UDP.
    const bool udp_replay = (!dialog.accepted_refer.empty() && dialog.accepted_refer.udp) ||
        (!dialog.completed_control_.empty() && dialog.completed_control_.udp) ||
        (!dialog.completed_invite_client_.empty() && dialog.completed_invite_client_.udp);
    if (!udp_replay) {
      this->release_refer_dialog_();
      return;
    }
    for (auto &slot : this->completed_refers_) {
      if (slot) continue;
      auto *memory = RAMAllocator<CompletedRefer>().allocate(1);
      if (memory == nullptr) break;
      slot.reset(::new (memory) CompletedRefer());
      slot->accepted = std::move(this->refer_dialog_->accepted_refer);
      slot->control = std::move(this->refer_dialog_->completed_control_);
      slot->invite = std::move(this->refer_dialog_->completed_invite_client_);
      slot->expires_ms = millis() + SIP_TRANSACTION_TIMEOUT_MS;
      this->release_refer_dialog_();
      break;
    }
  }
  if (this->refer_dialog_ && this->refer_retiring_ && time_reached(millis(), this->refer_expires_))
    this->release_refer_dialog_();
}

}  // namespace voip_stack
}  // namespace esphome
#endif
