// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#include "voip_stack.h"
#include "sip_message.h"
#if defined(USE_ESPHOME_VOIP_REGISTRATION) || defined(USE_ESPHOME_VOIP_CONTACT_PHOTO)
#include "sip_transport.h"
#endif

#ifdef USE_ESP32

#include <cstring>

#include <esp_random.h>
#include <esp_system.h>
#include <lwip/inet.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#if defined(USE_WIFI) && defined(USE_WIFI_RUNTIME_ROAMING_SUPPRESSION)
#include "esphome/components/wifi/wifi_component.h"
#endif

namespace esphome {
namespace voip_stack {

static const char *const TAG = "voip_stack.fsm";

#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
static audio::AudioStreamInfo audio_stream_info_from_format(const AudioFormat &format) {
  return audio::AudioStreamInfo(audio_format_bits_per_sample(format), format.channels, format.sample_rate);
}
#endif

// === Call-identity helpers ===
// Mutex-guarded so the recv task and the main loop never observe a
// half-written std::string assignment to the per-call fields.

void VoipStack::set_call_identity_(const std::string &call_id,
                                      const std::string &caller_route,
                                      const std::string &caller_name,
                                      const std::string &dest_route,
                                      const std::string &dest_name, bool originated) {
  LockGuard l(this->call_state_mutex_);
  if (this->current_call_id_.empty() || this->current_call_id_ != call_id) {
    if (originated) {
      this->current_dialed_dest_name_ = dest_name;
    } else {
      this->current_dialed_dest_name_.clear();
    }
  }
  this->current_call_id_ = call_id;
  this->current_caller_route_id_ = caller_route;
  this->current_caller_name_ = caller_name;
  this->current_dest_route_id_ = dest_route;
  this->current_dest_name_ = dest_name;
}

void VoipStack::clear_call_identity_() {
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  if (this->transport_ != nullptr) this->transport_->set_outgoing_video_intent({});
#endif
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  this->pending_media_start_ = ApplicationMediaStart::NONE;
#endif
  LockGuard l(this->call_state_mutex_);
  this->incoming_setup_pending_ = false;
  this->incoming_media_answer_pending_ = false;
  this->incoming_answer_accepted_ = false;
  this->incoming_auto_answered_.store(false, std::memory_order_release);
  this->current_call_id_.clear();
  this->current_caller_route_id_.clear();
  this->current_caller_name_.clear();
  this->current_dest_route_id_.clear();
  this->current_dest_name_.clear();
  this->current_dialed_dest_name_.clear();
#ifdef USE_ESPHOME_VOIP_DISTINCTIVE_RINGTONES
  this->incoming_ringtone_ = nullptr;
#endif
#ifdef USE_ESPHOME_VOIP_CALLER_IMAGES
  this->incoming_photo_ = {};
#endif
}

VoipStack::CallSnapshot VoipStack::snapshot_call_identity_() const {
  LockGuard l(this->call_state_mutex_);
  return CallSnapshot{this->current_call_id_,
                      this->current_caller_route_id_, this->current_caller_name_,
                      this->current_dest_route_id_, this->current_dest_name_,
                      this->current_dialed_dest_name_};
}

std::string VoipStack::get_active_peer_name() const {
  LockGuard l(this->call_state_mutex_);
  if (this->current_call_id_.empty()) return {};
  return this->current_dialed_dest_name_.empty() ? this->current_caller_name_ : this->current_dest_name_;
}

#ifdef USE_ESPHOME_VOIP_CONTACT_PHOTO
const ContactEntry *VoipStack::get_active_peer_contact() const {
  const auto state = this->get_call_state();
  if (state == CallState::IDLE || call_state_is_terminating(state) || this->transport_ == nullptr) return nullptr;
  const auto *sip = static_cast<const SipTransport *>(this->transport_.get());
  std::string uri, account;
  if (!sip->get_dialog_peer(this->get_current_call_id_(), uri, account)) return nullptr;
  return this->phonebook_.find_peer(uri, account,
      [this](const ContactEntry &entry) { return this->get_contact_account_view(entry); });
}
#endif

std::string VoipStack::get_current_call_id_() const {
  LockGuard l(this->call_state_mutex_);
  return this->current_call_id_;
}

void VoipStack::set_terminal_response_(const std::string &call_id, const std::string &reason) {
  LockGuard l(this->call_state_mutex_);
  this->last_terminal_response_call_id_ = call_id;
  this->last_terminal_response_reason_ = reason;
  this->last_terminal_response_ms_ = millis();
}

void VoipStack::clear_terminal_response_() {
  LockGuard l(this->call_state_mutex_);
  this->last_terminal_response_call_id_.clear();
  this->last_terminal_response_reason_.clear();
  this->last_terminal_response_ms_ = 0;
}

void VoipStack::snapshot_terminal_response_(std::string *call_id, std::string *reason, uint32_t *age_ms) const {
  LockGuard l(this->call_state_mutex_);
  if (call_id) *call_id = this->last_terminal_response_call_id_;
  if (reason) *reason = this->last_terminal_response_reason_;
  if (age_ms) *age_ms = this->last_terminal_response_ms_ == 0
      ? UINT32_MAX
      : millis() - this->last_terminal_response_ms_;
}

bool VoipStack::recent_terminal_call_(const std::string &call_id, std::string *reason) const {
  if (call_id.empty()) {
    return false;
  }
  std::string cached_call_id;
  std::string cached_reason;
  uint32_t cached_age_ms = UINT32_MAX;
  this->snapshot_terminal_response_(&cached_call_id, &cached_reason, &cached_age_ms);
  if (cached_call_id != call_id || cached_age_ms > TERMINAL_RESPONSE_REPLAY_MS) {
    return false;
  }
  if (reason != nullptr) {
    *reason = cached_reason;
  }
  return true;
}

bool VoipStack::send_sip_ringing_(const std::string &call_id) {
  return this->transport_ != nullptr && this->transport_->send_ringing(call_id);
}

bool VoipStack::send_sip_bye_(const std::string &call_id) {
  return this->transport_ != nullptr && this->transport_->send_bye(call_id);
}

bool VoipStack::send_sip_cancel_(const std::string &call_id) {
  return this->transport_ != nullptr && this->transport_->send_cancel(call_id);
}

bool VoipStack::send_sip_final_response_(const std::string &call_id, const std::string &reason) {
  if (this->transport_ == nullptr) return false;
  uint16_t status = 486;
  if (reason == kReasonMediaIncompatible) status = 488;
  else if (reason == kReasonCancelled) status = 487;
  else if (reason == kReasonDeclined) status = 603;
  else if (reason == kReasonMediaSetupFailed || reason == kReasonProtocolError) status = 500;
  return this->transport_->send_final_response(call_id, status, reason);
}

bool VoipStack::send_sip_answer_(const std::string &call_id) {
  const CurrentMediaFormats formats = this->snapshot_current_media_formats_();
  return this->transport_ != nullptr &&
         this->transport_->send_answer(call_id, formats.caller_to_dest, formats.dest_to_caller);
}

bool VoipStack::send_sip_invite_(const std::string &call_id,
                                   const std::string &caller_route,
                                   const std::string &caller_name,
                                   const std::string &dest_route,
                                   const std::string &dest_name) {
  return this->transport_ != nullptr &&
         this->transport_->send_invite(call_id, caller_route, caller_name, dest_route, dest_name);
}

bool VoipStack::ignore_if_idle_or_stale_(const char *message_name,
                                           const std::string &call_id) const {
  if (this->call_state_.load(std::memory_order_acquire) == CallState::IDLE) {
    ESP_LOGD(TAG, "ignoring %s while idle (call_id=%s)", message_name, call_id.c_str());
    return true;
  }
  if (!call_id.empty()) {
    const std::string current_cid = this->get_current_call_id_();
    if (!current_cid.empty() && call_id != current_cid) {
      ESP_LOGD(TAG, "ignoring stale %s for call_id=%s (current=%s)",
               message_name, call_id.c_str(), current_cid.c_str());
      return true;
    }
  }
  return false;
}

// === Lifecycle / user actions ===

bool VoipStack::can_start_call_() const {
  if (this->runtime_shutting_down_.load(std::memory_order_acquire)) return false;
  if (this->call_state_.load(std::memory_order_acquire) != CallState::IDLE) {
    ESP_LOGW(TAG, "Cannot start call: already %s", this->get_call_state_str());
    return false;
  }
  if (this->transport_ != nullptr &&
      this->transport_->snapshot().terminal_transaction_pending) {
    ESP_LOGW(TAG,
             "Cannot start call: prior SIP dialog is still terminating");
    return false;
  }
  return true;
}

void VoipStack::start() { this->start_call_(); }

void VoipStack::start_call_() {
  // Publishing a selected contact can run user automations before we get here.
  if (!this->can_start_call_()) {
    this->pending_dialplan_target_.clear();
    return;
  }
  this->ha_media_fallback_pending_ = false;
  this->ha_media_fallback_attempted_ = false;
  this->start_call_attempt_(false);
}

void VoipStack::start_call_attempt_(bool via_ha) {
  const CallSnapshot previous = this->snapshot_call_identity_();
  std::string dial_ip = this->get_current_contact_ip();
  uint16_t dial_port = this->get_current_contact_port();
  uint16_t dial_rtp_port = this->get_current_contact_rtp_port();
  bool dial_sip_tcp = this->get_current_contact_sip_transport_tcp();

#ifdef USE_ESPHOME_VOIP_REGISTRATION
  const std::string outgoing_line = via_ha || this->force_direct_call_ ? "direct" :
      (this->pending_line_.empty() ? this->default_line_ : this->pending_line_);
  std::string registration_domain;
  auto *sip = static_cast<SipTransport *>(this->transport_.get());
  if (sip != nullptr) sip->clear_account_line();
  if (outgoing_line != "direct") {
    if (sip == nullptr || !sip->prepare_account_line(outgoing_line, &dial_ip, &dial_port, &dial_sip_tcp)) {
      this->pending_dialplan_target_.clear();
      this->defer([this]() { this->call_failed_trigger_.trigger("", "PBX account unavailable"); }); return;
    }
    registration_domain = sip->registration_account_domain(outgoing_line);
    dial_rtp_port = 0;
  }
#endif
  if (via_ha) {
    const auto *ha = this->phonebook_.find(this->ha_peer_name_);
    dial_ip = ha != nullptr ? ha->ip.c_str() : "";
    dial_port = ha != nullptr ? ha->port : 0;
    dial_rtp_port = ha != nullptr ? ha->rtp_port : 0;
    dial_sip_tcp = ha != nullptr && ha->sip_transport_tcp;
  }
  const std::string selected_dest = this->get_current_destination();
  const bool route_via_ha = via_ha || (
#ifdef USE_ESPHOME_VOIP_REGISTRATION
      outgoing_line == "direct" &&
#endif
      !this->ha_peer_name_.empty() && selected_dest == this->ha_peer_name_);
  const std::string dest_name = via_ha ? previous.dest_name : !this->pending_dialplan_target_.empty()
      ? this->pending_dialplan_target_
      : selected_dest.empty()
      ? (this->ha_peer_name_.empty() ? std::string("(unknown)") : this->ha_peer_name_)
      : selected_dest;
  std::string caller_route = this->device_route_id_.empty() ? this->device_name_ : this->device_route_id_;
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  if (sip != nullptr && outgoing_line != "direct") {
    caller_route = sip->registration_account_username(outgoing_line);
  }
#endif
#ifdef USE_VOIP_HA_AUTO_REGISTER
  // The legacy display-name action describes the primary HA account only.
  const std::string &caller_name = outgoing_line != "ha" && is_managed_account_id(outgoing_line)
      ? caller_route : this->get_caller_display_name();
#else
  const std::string &caller_name = this->device_name_;
#endif
  const std::string dest_route = via_ha ? previous.dest_route : !this->pending_dialplan_target_.empty()
      ? this->pending_dialplan_target_
      : (this->get_current_destination_route().empty()
             ? dest_name
             : this->get_current_destination_route());
  // Full SIP URIs remain usable without a phonebook/LDAP row. Registered
  // lines retain their registrar/proxy next hop; this only fills an otherwise
  // absent direct endpoint using the same SIP URI parser as the transport.
  if (!via_ha && dial_ip.empty()) {
    SipTargetParts direct_target;
    if (sip_parse_target_uri(dest_route, direct_target)) {
      dial_ip.assign(direct_target.host.data(), direct_target.host.size());
      dial_port = direct_target.port;
      if (direct_target.has_transport) dial_sip_tcp = direct_target.tcp;
    }
  }
  const std::string call_id = "esp-" + std::to_string(static_cast<unsigned>(esp_random())) + "-" + std::to_string(millis()) +
        "-" + std::to_string(static_cast<unsigned>(esp_random())) + "@esphome";

  if (dial_ip.empty() || dial_port == 0) {
    this->ha_media_fallback_pending_ = false;
    ESP_LOGE(TAG, "%s: SIP outgoing needs a SIP contact with host+port for '%s'", this->device_name_.c_str(),
             dest_name.c_str());
    // end_call_ intentionally ignores IDLE. Publish a short-lived CALLING
    // attempt with identity so invalid dial-plan routes still produce a
    // terminal reason and on_call_failed event instead of failing silently.
    this->clear_terminal_call_snapshot_();
    this->set_call_identity_(call_id, caller_route, caller_name, dest_route, dest_name, true);
    this->clear_terminal_response_();
    this->set_current_media_formats_(this->tx_audio_format_, this->rx_audio_format_, this->tx_audio_format_,
                                     this->rx_audio_format_);
    this->set_call_state_(CallState::CALLING);
    this->request_call_termination_(
        {CallEndReason::TRANSPORT_UNREACHABLE, nullptr,
         SipTerminationAction::NONE, false});
    return;
  }

  this->clear_terminal_call_snapshot_();
  this->set_remote_sip_transport_tcp(dial_sip_tcp);
  this->set_remote_endpoint(dial_ip, dial_port, dial_rtp_port);
  this->set_call_identity_(call_id, caller_route, caller_name,
                            dest_route, dest_name, true);
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
#ifdef USE_ESPHOME_VOIP_TONES
  this->stop_terminal_tone_();
#endif
  // Claim this receive session before any signaling can admit its RTP.
  this->reset_rx_audio_();
  if (this->transport_ != nullptr) {
    const auto peer = this->transport_->snapshot();
    this->prepared_peer_ip_ = peer.remote_ip_v4;
    this->prepared_peer_port_ = peer.remote_sip_port;
    this->prepared_peer_tcp_ = peer.sip_tcp;
  }
#endif
  this->set_call_state_(CallState::CALLING);
  this->calling_start_time_ = millis();
  if (this->get_current_call_id_() != call_id ||
      this->call_state_.load(std::memory_order_acquire) != CallState::CALLING)
    return;
  this->clear_terminal_response_();

  const std::string remote_uri =
#ifdef USE_ESPHOME_VOIP_REGISTRATION
      outgoing_line != "direct"
          ? sip_target_uri(dest_route, registration_domain)
          :
#endif
          sip_target_uri(dest_route, dial_ip + ":" + std::to_string(dial_port));
  this->defer([this, call_id, caller = caller_name, dest_name, remote_uri, route_via_ha, via_ha]() {
    if (!via_ha) this->outgoing_call_trigger_.trigger(call_id, caller, dest_name, remote_uri);
    if (route_via_ha) {
      this->bridge_request_trigger_.trigger(call_id, caller, dest_name, remote_uri);
    }
  });

  ESP_LOGI(TAG, "%s -> %s: calling... (call_id=%s)",
           this->device_name_.c_str(), dest_name.c_str(), call_id.c_str());
  this->set_current_media_formats_(this->tx_audio_format_, this->rx_audio_format_, this->tx_audio_format_,
                                   this->rx_audio_format_);
  this->set_audio_devices_active_(true);
  this->ha_media_fallback_pending_ = false;

#ifndef USE_ESPHOME_VOIP_STACK_SPEAKER
  // Without an asynchronous sink there is no yield or retained preparation.
  if (this->transport_ == nullptr || !this->transport_->originate(dial_ip, dial_port)) {
    ESP_LOGE(TAG, "%s: SIP originate to %s:%u failed", this->device_name_.c_str(), dial_ip.c_str(),
             (unsigned) dial_port);
    this->pending_dialplan_target_.clear();
    this->request_call_termination_(
        {CallEndReason::TRANSPORT_UNREACHABLE, nullptr, SipTerminationAction::NONE, false});
    return;
  }
#endif
  this->begin_application_media_start_(ApplicationMediaStart::ORIGINATE);
}

#ifdef USE_ESPHOME_VOIP_TONES
void VoipStack::stop_terminal_tone_() {
  if (!this->terminal_tone_ms_) return;
  this->reset_rx_audio_();
  if (this->speaker_ != nullptr) this->speaker_->stop();
  this->notify_audio_tasks_();
}
#endif

void VoipStack::stop() {
#ifdef USE_ESPHOME_VOIP_TONES
  this->stop_terminal_tone_();
#endif
  // Terminal states already own their reason and deferred IDLE transition. A
  // repeated button/API stop must not replace that snapshot with local_hangup.
  if (!this->is_active()) {
    if (this->audio_devices_active_.load(std::memory_order_acquire)) {
      this->set_audio_devices_active_(false);
    }
    return;
  }

  const std::string call_id = this->get_current_call_id_();
  const CallState state = this->call_state_.load(std::memory_order_acquire);
  ESP_LOGI(TAG, "%s: hanging up (state=%s call_id=%s origin_pc=%p)",
           this->device_name_.c_str(),
           call_state_to_str(state),
           call_id.c_str(),
           __builtin_extract_return_addr(__builtin_return_address(0)));

  this->request_call_termination_({CallEndReason::LOCAL_HANGUP, nullptr,
                                   SipTerminationAction::AUTO, true});
}

void VoipStack::answer_call() {
  if (!this->is_ringing()) {
    ESP_LOGW(TAG, "Cannot answer: not ringing (state=%s)", this->get_call_state_str());
    return;
  }

  if (!this->is_connected()) {
    ESP_LOGW(TAG, "Cannot answer: no connection");
    return;
  }

  const std::string call_id = this->get_current_call_id_();
  ESP_LOGI(TAG, "%s: answering call (call_id=%s)",
           this->device_name_.c_str(), call_id.c_str());
  this->complete_incoming_answer_(true);
}

void VoipStack::complete_incoming_answer_(bool send_answer) {
  const std::string call_id = this->get_current_call_id_();
  // A delayed-offer 200 carries our offer; the final RX geometry arrives in
  // its matching ACK. Do not claim devices/converters for provisional formats.
  const bool waiting = send_answer && this->incoming_media_answer_pending_;
  this->set_call_state_(CallState::CONNECTING);
  if (waiting) {
    // The UAS is the offerer here: prepare only RX, preserving Mic-before-ACK=false.
    this->incoming_setup_pending_ = true;
    this->calling_start_time_ = millis();
    this->begin_application_media_start_(ApplicationMediaStart::OFFER);
    return;
  }
  this->incoming_setup_pending_ = true;
  this->calling_start_time_ = millis();
  this->set_audio_devices_active_(true);
  this->begin_application_media_start_(send_answer ? ApplicationMediaStart::ANSWER : ApplicationMediaStart::CONFIRM);
}

void VoipStack::decline_call(const std::string &reason) {
  // A SIP rejection is a pre-call final response. Mid-call termination uses
  // BYE, so a YAML decline_call() during IN_CALL falls back to stop() to avoid
  // a misleading "declined" reaching the peer after we'd already accepted.
  if (this->call_state_.load(std::memory_order_acquire) == CallState::IN_CALL) {
    ESP_LOGD(TAG, "decline_call() during IN_CALL -> falling back to stop()");
    this->stop();
    return;
  }
  const bool cancelling_outgoing = this->is_calling();
  if (this->is_ringing()) {
    ESP_LOGI(TAG, "%s: declining incoming call", this->device_name_.c_str());
  } else if (this->is_calling()) {
    ESP_LOGI(TAG, "%s: cancelling SIP INVITE to %s",
             this->device_name_.c_str(), this->get_current_destination().c_str());
  } else {
    ESP_LOGW(TAG, "Cannot decline: no call in progress (state=%s)",
             this->get_call_state_str());
    return;
  }

  // Empty reason => peer treats as remote_hangup; non-empty surfaces as
  // user-visible "Call ended: X".
  // Cached so a retransmitted INVITE with this Call-ID replays the same
  // final response instead of being seen as a fresh ring.
  this->request_call_termination_(
      {reason.empty() ? CallEndReason::LOCAL_HANGUP : CallEndReason::DECLINED,
       reason.empty() ? nullptr : reason.c_str(),
       cancelling_outgoing ? SipTerminationAction::CANCEL
                           : SipTerminationAction::FINAL_RESPONSE,
       true});
}

void VoipStack::call_toggle() {
#ifdef USE_LDAP_DIRECTORY_BROWSE
  if (this->is_idle() && this->directory_navigation_ && this->directory_navigation_(0)) return;
#endif
  if (this->is_ringing()) {
    this->answer_call();
  } else if (this->is_active()) {
    this->stop();
  } else {
    this->start();
  }
}

// === State helpers ===

const char *VoipStack::get_state_str() const {
  return call_state_to_str(this->call_state_.load(std::memory_order_acquire));
}

void VoipStack::publish_state_() {
  if (this->call_state_.load(std::memory_order_acquire) == CallState::IDLE) {
    this->defer("initial-contact", [this]() {
      const bool initial_changed = this->maybe_select_initial_contact_();
      if (this->resolve_selected_dial_target_() || initial_changed) this->publish_destination_();
    });
  }
#ifdef USE_TEXT_SENSOR
  if (this->state_sensor_ != nullptr) {
    this->state_sensor_->publish_state(this->get_state_str());
  }
#endif
  this->publish_sip_snapshot_();
}

void VoipStack::clear_terminal_call_snapshot_() {
  this->last_terminal_call_id_.clear();
  this->last_terminal_direction_.clear();
  this->last_terminal_caller_name_.clear();
  this->last_terminal_dest_name_.clear();
  this->last_terminal_tx_audio_format_ = DEFAULT_AUDIO_FORMAT;
  this->last_terminal_rx_audio_format_ = DEFAULT_AUDIO_FORMAT;
}

void VoipStack::publish_last_reason_(const std::string &reason) {
  if (this->last_reason_ == reason) {
    return;
  }
  this->last_reason_ = reason;
#ifdef USE_TEXT_SENSOR
  if (this->last_reason_sensor_ != nullptr) {
    this->last_reason_sensor_->publish_state(reason);
  }
#endif
  this->publish_sip_snapshot_();
}

void VoipStack::set_audio_devices_active_(bool on) {
  const bool changed = this->audio_devices_active_.exchange(on, std::memory_order_acq_rel) != on;
  if (changed) {
#if defined(USE_WIFI) && defined(USE_WIFI_RUNTIME_ROAMING_SUPPRESSION)
    // One native Wi-Fi request belongs to this media owner.
    if (on && wifi::global_wifi_component != nullptr) {
      wifi::global_wifi_component->request_roaming_suppression();
      this->wifi_roaming_suppressed_ = true;
    } else if (!on && this->wifi_roaming_suppressed_) {
      if (wifi::global_wifi_component != nullptr)
        wifi::global_wifi_component->release_roaming_suppression();
      this->wifi_roaming_suppressed_ = false;
    }
#endif
    this->reset_peer_audio_watchdog_(on);
    this->notify_audio_tasks_();
  }
#ifdef USE_ESPHOME_VOIP_STACK_MIC
  // Outgoing preparation may start capture before a recvonly answer arrives.
  // Reconcile only our own listener request, without stopping another consumer.
  const bool requested = on && this->get_current_tx_audio_format_().is_valid();
  if (this->microphone_requested_.exchange(requested, std::memory_order_acq_rel) != requested) {
    if (this->microphone_) {
      if (requested) this->microphone_->start();
      else this->microphone_->stop();
    }
    if (this->microphone_source_) {
      if (requested) this->microphone_source_->start();
      else this->microphone_source_->stop();
    }
  }
#endif
}

void VoipStack::start_speaker_for_current_rx_() {
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  const AudioFormat format = this->get_current_rx_audio_format_();
  if (this->speaker_ == nullptr || !format.is_valid()) return;
  this->speaker_->set_audio_stream_info(audio_stream_info_from_format(format));
#ifdef USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG
  this->debug_rx_startup_event_(RxStartupEvent::SPEAKER_START_REQUEST,
                                this->rx_audio_revision_.load(std::memory_order_acquire));
#endif
  this->speaker_->start();
#endif
}

bool VoipStack::prepare_speaker_for_current_rx_() {
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  const AudioFormat format = this->get_current_rx_audio_format_();
  if (this->speaker_ == nullptr || !format.is_valid()) return true;
  const auto& current = this->speaker_->get_audio_stream_info();
  const bool matches = current.get_sample_rate() == format.sample_rate && current.get_channels() == format.channels &&
                       current.get_bits_per_sample() == audio_format_bits_per_sample(format);
  const uint32_t revision = this->rx_audio_revision_.load(std::memory_order_acquire);
  if (!matches && this->rx_playout_phase_(revision) != RxPlayoutPhase::STOPPED) {
    const uint32_t next = this->rx_audio_revision_.fetch_add(1, std::memory_order_acq_rel) + 1;
    this->rx_playout_state_.store(next << 3U, std::memory_order_release);
  }
  if (!matches && !this->speaker_->is_stopped()) {
    this->speaker_->stop();
    return false;
  }
  if (matches && this->speaker_->is_running()) return true;
  if (this->speaker_->is_stopped()) this->start_speaker_for_current_rx_();
  return this->speaker_->is_running();
#else
  return true;
#endif
}

void VoipStack::begin_application_media_start_(ApplicationMediaStart action) {
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
#ifdef USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG
  if (action != ApplicationMediaStart::CONFIRM) {
    this->debug_output_first_us_.store(0, std::memory_order_relaxed);
    this->debug_output_last_us_.store(0, std::memory_order_relaxed);
    this->debug_zero_output_us_ = this->debug_drop_output_us_ = 0;
  }
#endif
  // Matching answer/ACK geometry keeps the receiver already prepared before
  // the offer; only a new format/source/revision invalidates that readiness.
  this->pending_media_start_ = action;
  this->enable_loop_soon_any_context();
  this->pump_application_media_start_();
#else
  this->finish_application_media_start_(action);
#endif
}

void VoipStack::pump_application_media_start_() {
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  const ApplicationMediaStart action = this->pending_media_start_;
  if (action == ApplicationMediaStart::NONE) return;
  const uint32_t revision = this->rx_audio_revision_.load(std::memory_order_acquire);
  const CallState state = this->call_state_.load(std::memory_order_acquire);
  const bool allowed =
      action == ApplicationMediaStart::ORIGINATE
          ? state == CallState::CALLING
          : state == CallState::CONNECTING || (action == ApplicationMediaStart::CONFIRM &&
                                               (state == CallState::CALLING || state == CallState::REMOTE_RINGING));
  if (!allowed) {
    this->pending_media_start_ = ApplicationMediaStart::NONE;
    return;
  }
  if (millis() - this->calling_start_time_ >= INVITE_NO_RESPONSE_TIMEOUT_MS) {
    ESP_LOGE(TAG, "RX playback clock did not prepare before the media deadline");
    const SipTerminationAction disposition =
        action == ApplicationMediaStart::ORIGINATE ? SipTerminationAction::NONE
        : (action == ApplicationMediaStart::ANSWER || action == ApplicationMediaStart::OFFER)
            ? SipTerminationAction::FINAL_RESPONSE
            : SipTerminationAction::BYE;
    this->request_call_termination_({CallEndReason::TIMEOUT, kReasonMediaSetupFailed, disposition, true});
    return;
  }
  if (!this->prepare_speaker_for_current_rx_() ||
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
      !this->prepare_rx_playout_() ||
#endif
      this->pending_media_start_ != action || this->rx_audio_revision_.load(std::memory_order_acquire) != revision)
    return;
  this->pending_media_start_ = ApplicationMediaStart::NONE;
  this->finish_application_media_start_(action);
#endif
}

void VoipStack::finish_application_media_start_(ApplicationMediaStart action) {
  if (action == ApplicationMediaStart::NONE) return;
  const CallState state = this->call_state_.load(std::memory_order_acquire);
  const bool allowed =
      action == ApplicationMediaStart::ORIGINATE
          ? state == CallState::CALLING
          : state == CallState::CONNECTING || (action == ApplicationMediaStart::CONFIRM &&
                                               (state == CallState::CALLING || state == CallState::REMOTE_RINGING));
  if (!allowed) return;
  if (action == ApplicationMediaStart::ORIGINATE) {
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
    // Public next-call setters may run while this sink starts. Restore only
    // the fixed peer selected for this attempt, never a changed contact/line.
    in_addr address{};
    address.s_addr = htonl(this->prepared_peer_ip_);
    char peer[16];
    inet_ntoa_r(address, peer, sizeof(peer));
    if (this->transport_ != nullptr) this->transport_->set_sip_signaling_transport(this->prepared_peer_tcp_);
    if (this->prepared_peer_ip_ == 0 || this->prepared_peer_port_ == 0 || this->transport_ == nullptr ||
        !this->transport_->originate(peer, this->prepared_peer_port_)) {
      this->request_call_termination_(
          {CallEndReason::TRANSPORT_UNREACHABLE, nullptr, SipTerminationAction::NONE, false});
      return;
    }
#endif
    const CallSnapshot call = this->snapshot_call_identity_();
    if (call.call_id.empty()) return;
    // Local preparation must not consume the remote INVITE response budget.
    this->calling_start_time_ = millis();
    if (!this->send_sip_invite_(call.call_id, call.caller_route, call.caller_name, call.dest_route, call.dest_name)) {
      ESP_LOGE(TAG, "SIP INVITE send failed");
      this->request_call_termination_({CallEndReason::PROTOCOL_ERROR, nullptr, SipTerminationAction::NONE, false});
    }
    this->pending_dialplan_target_.clear();
    return;
  }
  const std::string call_id = this->get_current_call_id_();
  if (call_id.empty()) return;
  if (action == ApplicationMediaStart::OFFER) {
    if (!this->send_sip_answer_(call_id)) {
      if (this->transport_) this->transport_->abort_media_path();
      this->request_call_termination_({CallEndReason::PROTOCOL_ERROR, nullptr, SipTerminationAction::NONE, false});
      return;
    }
    this->incoming_answer_accepted_ = true;
    this->incoming_setup_pending_ = false;
    return;
  }
  const bool send_answer = action == ApplicationMediaStart::ANSWER;
  if (this->transport_ && !this->transport_->prepare_media_path()) {
    ESP_LOGE(TAG, "%s: RTP prepare failed while starting media", this->device_name_.c_str());
    this->request_call_termination_({CallEndReason::TRANSPORT_UNREACHABLE, kReasonMediaSetupFailed,
                                     send_answer ? SipTerminationAction::FINAL_RESPONSE : SipTerminationAction::BYE,
                                     send_answer});
    return;
  }
  if (send_answer) {
    if (!this->send_sip_answer_(call_id)) {
      if (this->transport_) this->transport_->abort_media_path();
      this->request_call_termination_({CallEndReason::PROTOCOL_ERROR, nullptr, SipTerminationAction::NONE, false});
      return;
    }
    this->incoming_answer_accepted_ = true;
  }
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  if (!this->activate_rx_playout_()) {
    ESP_LOGE(TAG, "RX playback clock is not ready for media activation");
    this->request_call_termination_(
        {CallEndReason::TRANSPORT_UNREACHABLE, kReasonMediaSetupFailed, SipTerminationAction::BYE, false});
    return;
  }
#endif
  this->reset_peer_audio_watchdog_(true);
#ifdef USE_ESPHOME_VOIP_EARLY_MEDIA
  // Keep the jitter queue live across confirmation of the same source.
  if (action == ApplicationMediaStart::CONFIRM && this->media_rx_queue_depth_.load(std::memory_order_acquire))
    this->first_audio_received_.store(true, std::memory_order_release);
#endif
  if (this->transport_ && !this->transport_->commit_media_path()) {
    this->transport_->abort_media_path();
    this->request_call_termination_({CallEndReason::TRANSPORT_UNREACHABLE, nullptr, SipTerminationAction::BYE, false});
    return;
  }
  this->incoming_setup_pending_ = false;
  this->set_call_state_(CallState::CONNECTING);
  this->set_in_call_(true);
}

void VoipStack::reset_peer_audio_watchdog_(bool seed_from_transport) {
  uint32_t baseline_rx_packets = 0;
  if (seed_from_transport && this->transport_ != nullptr) {
    baseline_rx_packets = this->transport_->received_audio_packets();
  }
  this->first_audio_received_.store(false, std::memory_order_release);
  // Seed on media start so a peer that never sends its first RTP packet is
  // covered by the same timeout as a stream that stops later.
  uint32_t watchdog_start = seed_from_transport ? millis() : 0;
  if (seed_from_transport && watchdog_start == 0) watchdog_start = 1;
  this->last_peer_audio_ms_.store(watchdog_start, std::memory_order_release);
  this->media_timeout_rtp_rx_packets_.store(baseline_rx_packets, std::memory_order_release);
}

void VoipStack::set_in_call_(bool on) {
  if (on) {
    if (this->call_state_.load(std::memory_order_acquire) == CallState::IN_CALL) return;
    const std::string call_id = this->get_current_call_id_();
    std::string terminal_reason;
    if (this->recent_terminal_call_(call_id, &terminal_reason)) {
      ESP_LOGD(TAG, "Refusing IN_CALL for terminal call_id=%s reason=%s",
               call_id.c_str(),
               terminal_reason.empty() ? "(none)" : terminal_reason.c_str());
      this->publish_state_();
      return;
    }
  }
  if (on) {
    this->set_audio_devices_active_(true);
    // The media owner already seeded RX liveness before enabling its producer.
    // Keep that current-call progress intact while publishing IN_CALL.

    // Drop stale frames from the previous call before audio resumes.
#ifdef USE_ESPHOME_VOIP_STACK_MIC
    this->reset_mic_buffer_();
    this->media_tx_queue_depth_.store(0, std::memory_order_relaxed);
    this->media_tx_queue_drops_.store(0, std::memory_order_relaxed);
#ifdef USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG
    this->media_tx_queue_drop_bytes_.store(0, std::memory_order_relaxed);
#endif
#endif
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
    // This call's receive session was claimed before signaling/media start.
    // Keep any current-call prebuffer already admitted by the RTP worker.
    this->start_speaker_for_current_rx_();
#endif
#ifdef USE_ESPHOME_VOIP_STACK_DC_OFFSET_REMOVAL
    for (auto &state : this->dc_blockers_) state = {};
    this->dc_channel_phase_ = 0;
#endif

    // RX is already active in its media owner; this public state enables TX.
    this->set_call_state_(CallState::IN_CALL);  // publishes state internally
  } else {
    if (this->transport_) this->transport_->stop_audio_path();
#ifdef USE_ESPHOME_VOIP_STACK_MIC
    this->reset_mic_buffer_();
    this->media_tx_queue_depth_.store(0, std::memory_order_relaxed);
    this->media_tx_queue_drops_.store(0, std::memory_order_relaxed);
#ifdef USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG
    this->media_tx_queue_drop_bytes_.store(0, std::memory_order_relaxed);
#endif
#endif
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
    this->reset_rx_audio_();
#ifdef USE_ESPHOME_VOIP_TONES
    // Release SIP and capture immediately. Only the local sink remains in
    // preroll for two short pulses, cancellable by stop() or a new dialog.
    const auto terminal = this->pending_end_tone_;
    this->pending_end_tone_ = ProgressTone::NONE;
    if (terminal != ProgressTone::NONE && this->speaker_ != nullptr &&
        this->get_current_rx_audio_format_().is_valid() && !this->speaker_->get_mute_state() &&
        this->get_volume() > 0.001f) {
      this->terminal_tone_started_ = millis();
      this->terminal_tone_ms_ = progress_pattern(this->tone_country_, terminal).terminal_ms();
      const uint32_t revision = this->rx_audio_revision_.load(std::memory_order_acquire);
      this->progress_tone_.store(terminal, std::memory_order_release);
      this->rx_playout_state_.store((revision << 3U) | static_cast<uint8_t>(RxPlayoutPhase::READY),
                                    std::memory_order_release);
      this->notify_audio_tasks_();
      this->enable_loop_soon_any_context();
    } else
#endif
    if (this->speaker_ != nullptr) {
      this->speaker_->stop();
    }
#endif
    this->publish_state_();
  }
}

void VoipStack::notify_audio_tasks_() {
#ifdef USE_ESPHOME_VOIP_STACK_MIC
  if (this->tx_task_handle_ != nullptr) {
    xTaskNotifyGive(this->tx_task_handle_);
  }
#endif
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  if (this->rx_task_handle_ != nullptr) {
    xTaskNotifyGive(this->rx_task_handle_);
  }
#endif
}

void VoipStack::set_call_state_(CallState new_state) {
#ifdef USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG
  // Dump only after quiescence and before IDLE admits another dialog.
  if (new_state == CallState::IDLE && this->transport_) this->transport_->dump_startup_trace();
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  if (new_state == CallState::IDLE && this->audio_debug_) {
    ESP_LOGI(TAG, "RXClock first_output=%u last_output=%u zero_last_output=%u drop_last_output=%u",
             (unsigned) this->debug_output_first_us_.load(std::memory_order_relaxed),
             (unsigned) this->debug_output_last_us_.load(std::memory_order_relaxed),
             (unsigned) this->debug_zero_output_us_, (unsigned) this->debug_drop_output_us_);
  }
#endif
#endif
  if (new_state != CallState::IDLE) {
    this->enable_loop_soon_any_context();
  }
  // Atomic exchange so concurrent callers (SIP receive task vs main-loop
  // ringing_timeout) can't both fire the triggers; the loser sees
  // old==new and returns.
  CallState old_state = this->call_state_.exchange(new_state, std::memory_order_acq_rel);
  if (old_state == new_state) return;
#if defined(USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG) && defined(USE_ESPHOME_VOIP_STACK_SPEAKER)
  if (new_state == CallState::IN_CALL) {
    this->debug_rx_startup_event_(RxStartupEvent::IN_CALL_GATE,
                                  this->rx_audio_revision_.load(std::memory_order_acquire));
  }
#endif
  if ((old_state == CallState::IN_CALL) != (new_state == CallState::IN_CALL)) {
    this->notify_audio_tasks_();
  }

  const CallSnapshot trigger_call = this->snapshot_call_identity_();
  std::string trigger_peer = !trigger_call.dialed_dest_name.empty()
                                 ? trigger_call.dest_name
                                 : trigger_call.caller_name;
  if (trigger_peer.empty()) trigger_peer = this->get_current_destination();
  if (new_state == CallState::IN_CALL && !trigger_peer.empty()) {
    ESP_LOGI(TAG, "%s: %s -> %s with %s", this->device_name_.c_str(),
             call_state_to_str(old_state), call_state_to_str(new_state),
             trigger_peer.c_str());
  } else {
    ESP_LOGI(TAG, "%s: %s -> %s", this->device_name_.c_str(),
             call_state_to_str(old_state), call_state_to_str(new_state));
  }

  // Defer trigger fires to the main loop: call-state changes come from
  // the voip_srv task on Core 1, but on_* actions often touch LVGL
  // which must run on the main loop. Running inline trips the WD.
  this->defer([this, new_state]() { this->state_callback_.call(new_state); });
  switch (new_state) {
    case CallState::IDLE:
      this->defer([this]() { this->idle_trigger_.trigger(); });
      this->defer([this]() { this->publish_caller_(""); });
      break;
    case CallState::CALLING:
      this->publish_last_reason_("");
      this->defer([this, trigger_peer]() { this->calling_trigger_.trigger(trigger_peer); });
      break;
    case CallState::REMOTE_RINGING:
      this->publish_last_reason_("");
      this->defer([this, trigger_peer, call_id = trigger_call.call_id]() {
        if (this->call_state_.load(std::memory_order_acquire) == CallState::REMOTE_RINGING &&
            this->get_current_call_id_() == call_id) this->dest_ringing_trigger_.trigger(trigger_peer);
      });
      break;
    case CallState::RINGING:
      this->publish_last_reason_("");
      this->defer([this, trigger_peer]() { this->ringing_trigger_.trigger(trigger_peer); });
      break;
    case CallState::CONNECTING:
      this->publish_last_reason_("");
      break;
    case CallState::IN_CALL:
      this->publish_last_reason_("");
      this->defer([this, trigger_peer, call_id = trigger_call.call_id]() {
        if (this->is_in_call() && this->get_current_call_id_() == call_id)
          this->in_call_trigger_.trigger(trigger_peer);
      });
      break;
    case CallState::TERMINATING:
    case CallState::BUSY:
    case CallState::DECLINED:
    case CallState::CANCELLED:
    case CallState::MEDIA_INCOMPATIBLE:
    case CallState::TRANSPORT_UNREACHABLE:
    case CallState::AUTH_REQUIRED_UNSUPPORTED:
      break;
  }

  this->publish_state_();
}

void VoipStack::request_call_termination_(const TerminationIntent &intent) {
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  this->pending_media_start_ = ApplicationMediaStart::NONE;
  const uint32_t stopped = this->rx_audio_revision_.fetch_add(1, std::memory_order_acq_rel) + 1;
  this->rx_playout_state_.store(stopped << 3U, std::memory_order_release);
  if (this->rx_task_handle_ != nullptr) xTaskNotifyGive(this->rx_task_handle_);
#endif
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  if (this->transport_ != nullptr) static_cast<SipTransport *>(this->transport_.get())->clear_account_line();
#endif
  const CallState state = this->call_state_.load(std::memory_order_acquire);
  if (call_state_is_terminating(state)) {
    // A late final response or transport callback may complete the winning
    // terminal transaction. It may advance that transaction to IDLE, but must
    // not replace its reason, identity snapshot or SIP disposition.
    this->finish_call_termination_();
    return;
  }
  const std::string call_id = this->get_current_call_id_();
  const std::string detail = intent.detail == nullptr ? std::string() : intent.detail;
  const TerminationSnapshot snapshot{
      state,
      this->transport_ != nullptr && this->transport_->is_connected(),
      !call_id.empty(),
      this->incoming_setup_pending_ && !call_id.empty(),
  };
  TerminationIntent disposition = intent;
  if (disposition.sip_action == SipTerminationAction::AUTO &&
      state == CallState::CONNECTING) {
    // Preparation before an incoming answer still owns a final response.
    // After a 2xx/ACK, CANCEL cannot undo the confirmed dialog; the existing
    // transport retains BYE until its matching ACK when necessary.
    disposition.sip_action = this->incoming_setup_pending_ && !this->incoming_answer_accepted_
                                ? SipTerminationAction::FINAL_RESPONSE : SipTerminationAction::BYE;
  }
  dispatch_call_termination(
      snapshot, disposition,
      [this, &call_id, &detail]() {
        this->set_terminal_response_(call_id, detail);
      },
      [this, &call_id, &detail](SipTerminationAction action) {
        switch (action) {
          case SipTerminationAction::CANCEL:
            return this->send_sip_cancel_(call_id);
          case SipTerminationAction::BYE:
            return this->send_sip_bye_(call_id);
          case SipTerminationAction::FINAL_RESPONSE:
            this->send_sip_final_response_(call_id, detail);
            return false;
          case SipTerminationAction::AUTO:
          case SipTerminationAction::NONE:
            return false;
        }
        return false;
      },
      [this, &intent, &detail]() { this->end_call_(intent.reason, detail); },
      [this]() {
        this->set_in_call_(false);
        this->set_audio_devices_active_(false);
      },
      [this]() {
        if (this->transport_ != nullptr) this->transport_->disconnect();
      });
}

void VoipStack::end_call_(CallEndReason reason, const std::string &detail) {
  if (this->call_state_.load(std::memory_order_acquire) == CallState::IDLE &&
      !this->incoming_setup_pending_) return;
  this->pending_dialplan_target_.clear();
  if (reason == CallEndReason::MEDIA_INCOMPATIBLE && this->ha_media_fallback_pending_) {
    // End only this SIP attempt. The user is still placing the same call.
    // Retain its destination, but reject late signals from the old dialog.
    {
      LockGuard lock(this->call_state_mutex_);
      this->current_call_id_.clear();
    }
    this->set_call_state_(CallState::CALLING);
    this->defer([this]() { this->finish_call_termination_(); });
    return;
  }
  this->ha_media_fallback_pending_ = false;

  std::string reason_str = detail.empty() ? call_end_reason_to_str(reason) : detail;
  const CallSnapshot call = this->snapshot_call_identity_();
  std::string peer = !call.dialed_dest_name.empty() ? call.dest_name : call.caller_name;
  if (peer.empty()) peer = this->get_current_destination();
  const std::string call_id = call.call_id;
  this->last_terminal_call_id_ = call.call_id;
  this->last_terminal_caller_name_ = call.caller_name;
  this->last_terminal_dest_name_ = !call.dialed_dest_name.empty()
                                       ? call.dialed_dest_name
                                       : call.dest_name;
  const CurrentMediaFormats formats = this->snapshot_current_media_formats_();
  this->last_terminal_tx_audio_format_ = formats.tx;
  this->last_terminal_rx_audio_format_ = formats.rx;
  if (!call.dialed_dest_name.empty()) {
    this->last_terminal_direction_ = "outgoing";
  } else if (!call.call_id.empty()) {
    this->last_terminal_direction_ = "incoming";
  } else {
    this->last_terminal_direction_.clear();
  }
  ESP_LOGI(TAG, "%s: call ended (%s) call_id=%s",
           this->device_name_.c_str(), reason_str.c_str(),
           call_id.empty() ? "(none)" : call_id.c_str());
  this->publish_last_reason_(reason_str);
  CallState terminal_state = CallState::TERMINATING;
  switch (reason) {
    case CallEndReason::BUSY:
      terminal_state = CallState::BUSY;
      break;
    case CallEndReason::DECLINED:
      terminal_state = CallState::DECLINED;
      break;
    case CallEndReason::CANCELLED:
      terminal_state = CallState::CANCELLED;
      break;
    case CallEndReason::MEDIA_INCOMPATIBLE:
      terminal_state = CallState::MEDIA_INCOMPATIBLE;
      break;
    case CallEndReason::TRANSPORT_UNREACHABLE:
      terminal_state = CallState::TRANSPORT_UNREACHABLE;
      break;
    case CallEndReason::AUTH_REQUIRED_UNSUPPORTED:
    case CallEndReason::PROXY_AUTH_REQUIRED_UNSUPPORTED:
      terminal_state = CallState::AUTH_REQUIRED_UNSUPPORTED;
      break;
    default:
      terminal_state = CallState::TERMINATING;
      break;
  }
  this->set_call_state_(terminal_state);

  if (reason == CallEndReason::DECLINED ||
      reason == CallEndReason::TIMEOUT ||
      reason == CallEndReason::CANCELLED ||
      reason == CallEndReason::TRANSPORT_UNREACHABLE ||
      reason == CallEndReason::MEDIA_INCOMPATIBLE ||
      reason == CallEndReason::MEDIA_TIMEOUT ||
      reason == CallEndReason::AUTH_REQUIRED_UNSUPPORTED ||
      reason == CallEndReason::PROXY_AUTH_REQUIRED_UNSUPPORTED ||
      reason == CallEndReason::BUSY ||
      reason == CallEndReason::PROTOCOL_ERROR) {
    this->defer([this, peer, reason_str]() { this->call_failed_trigger_.trigger(peer, reason_str); });
  } else {
    this->defer([this, peer, reason_str]() { this->hangup_trigger_.trigger(peer, reason_str); });
  }
  // Clear per-call identity. Terminal response cache stays so a duplicate
  // INVITE can replay the same final response; cleared by the next accepted
  // INVITE.
  this->clear_call_identity_();

  this->defer([this]() { this->finish_call_termination_(); });
}

void VoipStack::finish_call_termination_() {
  if (this->transport_ != nullptr) {
    const auto transport = this->transport_->snapshot();
    if (transport.terminal_transaction_pending) {
      ESP_LOGD(TAG, "%s: terminal SIP transaction pending, retaining terminal state",
               this->device_name_.c_str());
      return;
    }
    if (transport.media_lifecycle_phase != 0) {
      ESP_LOGD(TAG, "%s: media cleanup pending, retaining terminal state",
               this->device_name_.c_str());
      return;
    }
  }
  const CallState state = this->call_state_.load(std::memory_order_acquire);
  if (this->ha_media_fallback_pending_ && state == CallState::CALLING) {
    this->start_call_attempt_(true);
    return;
  }
  switch (state) {
    case CallState::TERMINATING:
    case CallState::BUSY:
    case CallState::DECLINED:
    case CallState::CANCELLED:
    case CallState::MEDIA_INCOMPATIBLE:
    case CallState::TRANSPORT_UNREACHABLE:
    case CallState::AUTH_REQUIRED_UNSUPPORTED:
      this->set_call_state_(CallState::IDLE);
      this->publish_destination_();
      break;
    default:
      break;
  }
}

// === Transport callbacks ===

void VoipStack::on_audio_received_(const TransportAudioFrame &frame) {
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  const auto phase = this->rx_playout_phase_(this->rx_audio_revision_.load(std::memory_order_acquire));
  if (phase != RxPlayoutPhase::ACTIVE) {
#ifdef USE_ESPHOME_VOIP_EARLY_MEDIA
    // The verified RTP worker may run before the loop drains its deferred
    // 18x. Queue those packets but keep the sink gated until activation.
    const auto state = this->call_state_.load(std::memory_order_acquire);
    if (phase != RxPlayoutPhase::READY || (state != CallState::CALLING && state != CallState::REMOTE_RINGING))
      return;
#else
    return;
#endif
  }
#else
  const CallState state = this->call_state_.load(std::memory_order_acquire);
  if (state != CallState::CONNECTING && state != CallState::IN_CALL) {
    return;
  }
#endif
  const AudioFormat rx_format = frame.format_packed != 0
                                    ? unpack_audio_format(frame.format_packed)
                                    : this->get_current_rx_audio_format_();
  const size_t expected = rx_format.nominal_frame_bytes();
  if ((rx_format.codec == AudioCodec::PCM && frame.bytes != expected) ||
      (rx_format.codec == AudioCodec::OPUS && frame.bytes > 1275U)) {
    ESP_LOGW(TAG,
             "Dropping VoIP audio frame with wrong size: got %u bytes, "
             "expected %u for rx format %u:%u:%u:%u",
             (unsigned) frame.bytes, (unsigned) expected, (unsigned) rx_format.sample_rate,
             (unsigned) rx_format.pcm_format, (unsigned) rx_format.channels, (unsigned) rx_format.frame_ms);
    return;
  }
  // First inbound audio is the strongest "call established" signal; gates
  // the 200 OK echo loop in on_sip_signal_received_() and arms media timeout.
  this->first_audio_received_.store(true, std::memory_order_release);
  this->last_peer_audio_ms_.store(millis(), std::memory_order_release);
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  if (this->speaker_) {
    this->enqueue_rx_frame_(frame);
  }
#endif

}

void VoipStack::on_sip_signal_received_(const SipSignal &msg) {
  const std::string &in_call_id = msg.call_id;
  const std::string &in_caller_route = msg.caller_route;
  const std::string &in_caller_name = msg.caller_name;
  const std::string &in_dest_route = msg.dest_route;
  const std::string &in_dest_name = msg.dest_name;
  const std::string &in_reason = msg.reason;

  switch (msg.type) {
    case SipSignalType::INVITE: {
      const std::string &incoming_cid = in_call_id;
      const CallState state = this->call_state_.load(std::memory_order_acquire);

      if (state != CallState::IDLE) {
        // SipTransport owns transaction collisions, retransmissions, glare and
        // in-dialog re-INVITEs and has already replied before emitting an
        // application signal. Never let the UI FSM terminate or replace its
        // current dialog in response to a second transaction authority.
        ESP_LOGW(TAG,
                 "%s: unexpected INVITE callback while state=%s; retaining "
                 "the current dialog",
                 this->device_name_.c_str(), call_state_to_str(state));
        break;
      }

      std::string cached_cid, cached_reason;
      uint32_t cached_age_ms = UINT32_MAX;
      this->snapshot_terminal_response_(&cached_cid, &cached_reason, &cached_age_ms);
      if (!cached_cid.empty() && incoming_cid == cached_cid &&
          cached_age_ms <= TERMINAL_RESPONSE_REPLAY_MS) {
        ESP_LOGD(TAG, "Replaying cached SIP final response for %s", incoming_cid.c_str());
        this->send_sip_final_response_(incoming_cid, cached_reason);
        break;
      }

      if (this->do_not_disturb_) {
        ESP_LOGI(TAG, "%s: do-not-disturb active - 486 Busy Here inbound call from %s",
                 this->device_name_.c_str(),
                 in_caller_name.empty() ? "(unknown caller)" : in_caller_name.c_str());
        this->set_terminal_response_(incoming_cid, kReasonBusy);
        this->send_sip_final_response_(incoming_cid, kReasonBusy);
        if (this->transport_ != nullptr) {
          this->transport_->disconnect();
        }
        break;
      }

      AudioFormat caller_to_dest = disabled_audio_format();
      AudioFormat dest_to_caller = disabled_audio_format();
      const bool receive = msg.caller_tx_formats.count != 0 && this->rx_audio_formats_.count != 0;
      const bool send = msg.caller_rx_formats.count != 0 && this->tx_audio_formats_.count != 0;
      if ((!receive && !send) ||
          (receive && !choose_common_audio_format(msg.caller_tx_formats, this->rx_audio_formats_, &caller_to_dest)) ||
          (send && !choose_common_audio_format(msg.caller_rx_formats, this->tx_audio_formats_, &dest_to_caller))) {
        ESP_LOGW(TAG,
                 "%s: inbound INVITE from %s has no compatible audio format - "
                 "488 media_incompatible",
                 this->device_name_.c_str(), in_caller_name.empty() ? "(unknown caller)" : in_caller_name.c_str());
        this->set_terminal_response_(incoming_cid, kReasonMediaIncompatible);
        this->send_sip_final_response_(incoming_cid, kReasonMediaIncompatible);
        if (this->transport_ != nullptr) {
          this->transport_->disconnect();
        }
        break;
      }
      this->set_current_media_formats_(caller_to_dest, dest_to_caller, dest_to_caller, caller_to_dest);

      this->clear_terminal_call_snapshot_();
      const std::string dest_route = in_dest_route.empty()
          ? (this->device_route_id_.empty() ? this->device_name_ : this->device_route_id_)
          : in_dest_route;
      const std::string dest_name = in_dest_name.empty() ? this->device_name_ : in_dest_name;
      this->set_call_identity_(incoming_cid, in_caller_route, in_caller_name,
                                dest_route, dest_name);
#ifdef USE_ESPHOME_VOIP_CALLER_IMAGES
      // Only after INVITE admission. A busy or replayed request cannot replace this peer.
      this->incoming_photo_ = msg.incoming_photo;
#endif
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
#ifdef USE_ESPHOME_VOIP_TONES
      this->stop_terminal_tone_();
#endif
      this->reset_rx_audio_();
#endif
      this->incoming_setup_pending_ = true;
      this->incoming_media_answer_pending_ = msg.media_answer_pending;
      this->incoming_answer_accepted_ = false;
      this->clear_terminal_response_();
      if (this->transport_ != nullptr) {
        this->transport_->set_connected_identity(
            this->device_route_id_.empty() ? dest_route
                                           : this->device_route_id_,
            this->device_name_);
      }

      const char *local = this->device_name_.c_str();
      const char *remote = in_caller_name.empty() ? "(unknown caller)" : in_caller_name.c_str();
      ESP_LOGI(TAG, "%s <- %s: incoming call (call_id=%s)",
               local, remote, incoming_cid.c_str());

      this->publish_caller_(in_caller_name);
      const std::string remote_uri = in_caller_route.empty()
          ? std::string("sip:") + in_caller_name
          : std::string("sip:") + in_caller_route;
      this->defer([this, incoming_cid, in_caller_name, dest_name, remote_uri]() {
        this->incoming_call_trigger_.trigger(incoming_cid, in_caller_name, dest_name, remote_uri);
      });

      bool automatic = msg.from_registered_account && this->auto_answer_;
#ifdef USE_ESPHOME_VOIP_PAGING
      automatic = !msg.paging_manual_answer && (automatic || msg.paging_auto_answer);
#endif
      this->incoming_auto_answered_.store(automatic, std::memory_order_release);
      if (automatic) {
        this->complete_incoming_answer_(true);
      } else {
        if (!this->send_sip_ringing_(incoming_cid)) {
          ESP_LOGE(TAG, "%s: failed to send SIP ringing response", this->device_name_.c_str());
          this->request_call_termination_(
              {CallEndReason::PROTOCOL_ERROR, kReasonProtocolError,
               SipTerminationAction::FINAL_RESPONSE, true});
          break;
        }
        this->ringing_start_time_ = millis();
        this->incoming_setup_pending_ = false;
#ifdef USE_ESPHOME_VOIP_DISTINCTIVE_RINGTONES
        this->incoming_ringtone_ = msg.ringtone_url;
#endif
        this->set_call_state_(CallState::RINGING);
        ESP_LOGI(TAG, "%s: ringing (waiting for local answer)", this->device_name_.c_str());
      }
      break;
    }

    case SipSignalType::MEDIA_READY: {
      if (!this->incoming_media_answer_pending_ ||
          this->call_state_.load(std::memory_order_acquire) != CallState::CONNECTING ||
          in_call_id != this->get_current_call_id_()) break;
      this->incoming_media_answer_pending_ = false;
      if ((msg.selected_tx_format.is_valid() &&
           !audio_format_list_contains(this->tx_audio_formats_, msg.selected_tx_format)) ||
          (msg.selected_rx_format.is_valid() &&
           !audio_format_list_contains(this->rx_audio_formats_, msg.selected_rx_format)) ||
          (!msg.selected_tx_format.is_valid() && !msg.selected_rx_format.is_valid())) {
        this->request_call_termination_({CallEndReason::MEDIA_INCOMPATIBLE, nullptr,
                                        SipTerminationAction::BYE, false});
        break;
      }
      this->set_current_media_formats_(msg.selected_rx_format, msg.selected_tx_format,
                                       msg.selected_tx_format, msg.selected_rx_format);
      this->complete_incoming_answer_(false);
      break;
    }

    case SipSignalType::BYE: {
      if (this->ignore_if_idle_or_stale_("BYE", in_call_id)) break;
      ESP_LOGI(TAG, "%s: remote hung up (call_id=%s)",
               this->device_name_.c_str(),
               in_call_id.c_str());
      this->request_call_termination_(
          {CallEndReason::REMOTE_HANGUP, nullptr, SipTerminationAction::NONE,
           false});
      break;
    }

    case SipSignalType::TERMINAL_COMPLETE:
      this->finish_call_termination_();
      break;

    case SipSignalType::CONNECTED_IDENTITY: {
      if (this->ignore_if_idle_or_stale_("CONNECTED_IDENTITY", in_call_id)) {
        break;
      }
#ifdef USE_ESPHOME_VOIP_CALLER_IMAGES
      // UPDATE and committed REFER can replace a peer without replacing the application Call-ID.
      this->incoming_photo_ = {};
#endif
      if (msg.media_source_changed) {
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
        this->reset_rx_audio_(true);
#endif
        this->reset_peer_audio_watchdog_(true);
      }
      const CallSnapshot call = this->snapshot_call_identity_();
      const std::string connected_name = msg.connected_name.empty()
                                             ? msg.connected_route
                                             : msg.connected_name;
      if (connected_name.empty()) break;
      if (!call.dialed_dest_name.empty()) {
        this->set_call_identity_(
            call.call_id,
            call.caller_route,
            call.caller_name,
            msg.connected_route.empty() ? call.dest_route
                                        : msg.connected_route,
            connected_name);
        this->publish_destination_();
      } else {
        this->set_call_identity_(
            call.call_id,
            msg.connected_route.empty() ? call.caller_route
                                        : msg.connected_route,
            connected_name,
            call.dest_route,
            call.dest_name);
        this->publish_caller_(connected_name);
      }
#ifdef USE_ESPHOME_VOIP_PEER_EVENTS
      this->peer_changed_trigger_.trigger(this->get_active_peer_name());
#endif
      ESP_LOGI(TAG, "%s: connected identity is %s",
               this->device_name_.c_str(), connected_name.c_str());
      break;
    }

    case SipSignalType::STATUS_200_OK: {
      if (!in_call_id.empty()) {
        std::string terminal_reason;
        if (this->recent_terminal_call_(in_call_id, &terminal_reason)) {
          ESP_LOGD(TAG, "ignoring late 200 OK for terminal call_id=%s reason=%s",
                   in_call_id.c_str(),
                   terminal_reason.empty() ? "(none)" : terminal_reason.c_str());
          break;
        }
        const std::string current_cid = this->get_current_call_id_();
        if (!current_cid.empty() && in_call_id != current_cid) {
          ESP_LOGD(TAG, "ignoring stale 200 OK for call_id=%s (current=%s)",
                   in_call_id.c_str(), current_cid.c_str());
          break;
        }
      }
      const CallState state = this->call_state_.load(std::memory_order_acquire);
      if (state == CallState::CALLING || state == CallState::REMOTE_RINGING) {
        if ((msg.selected_tx_format.is_valid() &&
             !audio_format_list_contains(this->tx_audio_formats_, msg.selected_tx_format)) ||
            (msg.selected_rx_format.is_valid() &&
             !audio_format_list_contains(this->rx_audio_formats_, msg.selected_rx_format)) ||
            (!msg.selected_tx_format.is_valid() && !msg.selected_rx_format.is_valid())) {
          ESP_LOGE(TAG,
                   "%s: 200 OK confirmed an incompatible audio format; ending call",
                   this->device_name_.c_str());
          this->request_call_termination_(
              {CallEndReason::MEDIA_INCOMPATIBLE, nullptr,
               SipTerminationAction::BYE, false});
          break;
        }
#ifdef USE_ESPHOME_VOIP_TONES
        this->progress_tone_.store(ProgressTone::NONE, std::memory_order_release);
#endif
#ifdef USE_ESPHOME_VOIP_EARLY_MEDIA
        if (msg.media_source_changed) this->reset_rx_audio_();
#endif
        this->set_current_media_formats_(msg.selected_tx_format, msg.selected_rx_format, msg.selected_tx_format,
                                         msg.selected_rx_format);
        if (this->transport_ && !this->transport_->prepare_media_path()) {
          ESP_LOGE(TAG, "%s: RTP prepare failed after SIP answer", this->device_name_.c_str());
          this->request_call_termination_(
              {CallEndReason::TRANSPORT_UNREACHABLE, nullptr,
               SipTerminationAction::BYE, false});
          break;
        }
        ESP_LOGI(TAG, "%s: destination answered, preparing media (call_id=%s)",
                 this->device_name_.c_str(),
                 in_call_id.c_str());
        this->calling_start_time_ = millis();
        this->begin_application_media_start_(ApplicationMediaStart::CONFIRM);
      } else if (state == CallState::RINGING) {
        ESP_LOGI(TAG, "%s: answered remotely (by HA)", this->device_name_.c_str());
        this->answer_call();
      } else if (state == CallState::IN_CALL &&
                 !this->first_audio_received_.load(std::memory_order_acquire)) {
        ESP_LOGD(TAG, "200 OK repeat in IN_CALL (no audio yet) - re-echoing ACK");
        this->send_sip_answer_(this->get_current_call_id_());
      } else {
        const bool audio_seen = this->first_audio_received_.load(std::memory_order_acquire);
        ESP_LOGD(TAG, "200 OK ignored in state %s (audio_seen=%d)",
                 call_state_to_str(state), audio_seen);
      }
      break;
    }

    case SipSignalType::CANCEL:
      if (this->ignore_if_idle_or_stale_("CANCEL", in_call_id)) break;
      ESP_LOGI(TAG, "%s: remote cancelled call (call_id=%s)",
               this->device_name_.c_str(), in_call_id.c_str());
      this->request_call_termination_(
          {CallEndReason::CANCELLED, nullptr, SipTerminationAction::NONE,
           false});
      break;

    case SipSignalType::FINAL_RESPONSE:
    case SipSignalType::MEDIA_INCOMPATIBLE:
    case SipSignalType::AUTH_REQUIRED:
    case SipSignalType::PROXY_AUTH_REQUIRED:
    case SipSignalType::PROTOCOL_ERROR: {
      if (this->ignore_if_idle_or_stale_(sip_signal_type_name(msg.type), in_call_id)) break;
      CallEndReason reason = CallEndReason::DECLINED;
      if (msg.status_code == 486 || msg.status_code == 600 || in_reason == kReasonBusy) reason = CallEndReason::BUSY;
      else if (msg.status_code == 487 || in_reason == kReasonCancelled) reason = CallEndReason::CANCELLED;
      else if (msg.status_code == 488 || in_reason == kReasonMediaIncompatible) reason = CallEndReason::MEDIA_INCOMPATIBLE;
      else if (msg.status_code == 408 || in_reason == kReasonTimeout) reason = CallEndReason::TIMEOUT;
      else if (msg.status_code == 401 || in_reason == kReasonAuthRequiredUnsupported) reason = CallEndReason::AUTH_REQUIRED_UNSUPPORTED;
      else if (msg.status_code == 407 || in_reason == kReasonProxyAuthRequiredUnsupported) reason = CallEndReason::PROXY_AUTH_REQUIRED_UNSUPPORTED;
      else if (msg.type == SipSignalType::PROTOCOL_ERROR) reason = CallEndReason::PROTOCOL_ERROR;
      std::string detail;
      if (reason == CallEndReason::DECLINED && !in_reason.empty() && in_reason != kReasonDeclined) {
        detail = in_reason;
      }
      ESP_LOGI(TAG, "%s: SIP final status %u reason=%s call_id=%s",
               this->device_name_.c_str(), (unsigned) msg.status_code,
               detail.empty() ? call_end_reason_to_str(reason) : detail.c_str(),
               in_call_id.c_str());
      const CallSnapshot failed_attempt = this->snapshot_call_identity_();
      const CallState failed_state = this->call_state_.load(std::memory_order_acquire);
#ifdef USE_ESPHOME_VOIP_TONES
      if (msg.type == SipSignalType::FINAL_RESPONSE && !in_call_id.empty() &&
          this->audible_rx_revision_.load(std::memory_order_acquire) !=
              this->rx_audio_revision_.load(std::memory_order_acquire) &&
          (failed_state == CallState::CALLING || failed_state == CallState::REMOTE_RINGING))
        this->pending_end_tone_ = final_progress_tone(msg.status_code);
#endif
      if (reason == CallEndReason::MEDIA_INCOMPATIBLE &&
          (failed_state == CallState::CALLING || failed_state == CallState::REMOTE_RINGING ||
           failed_state == CallState::CONNECTING) &&
          !failed_attempt.dialed_dest_name.empty() && !this->ha_media_fallback_attempted_ &&
          !this->ha_peer_name_.empty() && this->get_current_destination() != this->ha_peer_name_ &&
          this->phonebook_.find(this->ha_peer_name_) != nullptr) {
        this->ha_media_fallback_pending_ = true;
        this->ha_media_fallback_attempted_ = true;
        ESP_LOGI(TAG, "No common direct format; continuing the call through HA");
      }
      this->request_call_termination_(
          {reason, detail.empty() ? nullptr : detail.c_str(),
           SipTerminationAction::NONE, false});
      // A malformed/incompatible 2xx still creates a confirmed SIP dialog.
      // SipTransport has already ACKed it and owns a retransmitted BYE; do not
      // clear that transaction here. A non-2xx 488 was reset by the transport
      // before the signal was emitted, so leaving it alone is also safe.
      break;
    }

    case SipSignalType::STATUS_PROGRESS:
    case SipSignalType::STATUS_180_RINGING: {
      const auto state = this->call_state_.load(std::memory_order_acquire);
      if ((state != CallState::CALLING && state != CallState::REMOTE_RINGING) ||
          in_call_id.empty() || in_call_id != this->get_current_call_id_() ||
          msg.status_code <= 100 || msg.status_code >= 200) break;
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
      if (this->pending_media_start_ == ApplicationMediaStart::CONFIRM) break;
#endif
#ifdef USE_ESPHOME_VOIP_EARLY_MEDIA
      // An early SDP answer authorizes RX only. The first accepted packet
      // replaces local ringback. Merely receiving SDP must not silence it.
      if (msg.early_media && msg.selected_rx_format.is_valid() &&
          audio_format_list_contains(this->rx_audio_formats_, msg.selected_rx_format)) {
        this->set_current_rx_audio_format_(msg.selected_rx_format);
        this->activate_rx_playout_();
      }
#endif
      if (msg.status_code == 180 && state == CallState::CALLING) {
#ifdef USE_ESPHOME_VOIP_TONES
        if (this->audible_rx_revision_.load(std::memory_order_acquire) !=
            this->rx_audio_revision_.load(std::memory_order_acquire)) {
          this->progress_tone_.store(ProgressTone::RINGBACK, std::memory_order_release);
          this->notify_audio_tasks_();
        }
#endif
        this->set_call_state_(CallState::REMOTE_RINGING);
      }
#ifdef USE_ESPHOME_VOIP_PROGRESS_EVENTS
      this->defer([this, code = msg.status_code, id = in_call_id]() {
        const auto current = this->call_state_.load(std::memory_order_acquire);
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
        if (this->pending_media_start_ == ApplicationMediaStart::CONFIRM) return;
#endif
        if ((current == CallState::CALLING || current == CallState::REMOTE_RINGING) &&
            id == this->get_current_call_id_()) this->call_progress_trigger_.trigger(code);
      });
#endif
      break;
    }

    case SipSignalType::OPTIONS:
      ESP_LOGD(TAG, "OPTIONS handled by SIP transport");
      break;

    default:
      ESP_LOGW(TAG, "Unknown SIP signal %s", sip_signal_type_name(msg.type));
      break;
  }
}

void VoipStack::on_connection_change_(bool connected) {
  if (connected) {
    // FSM stays IDLE until an INVITE arrives; can_accept_session_ has gated.
    return;
  }

  ESP_LOGI(TAG, "Transport disconnected");
  if (this->ha_media_fallback_pending_) {
    this->finish_call_termination_();
    return;
  }
  if (this->call_state_.load(std::memory_order_acquire) != CallState::IDLE) {
    this->request_call_termination_(
        {CallEndReason::TRANSPORT_UNREACHABLE, nullptr,
         SipTerminationAction::NONE, false});
  } else {
    this->set_audio_devices_active_(false);
    this->publish_caller_("");
    this->publish_state_();
  }
}

bool VoipStack::can_accept_session_() const {
  if (this->ha_media_fallback_pending_) return false;
  // CALLING already owns an application attempt while asynchronous speaker
  // preparation may still precede its first wire INVITE. Existing dialogs
  // authorize their own in-dialog traffic/retransmissions in SipTransport.
  CallState cs = this->call_state_.load(std::memory_order_acquire);
  return cs == CallState::IDLE;
}

}  // namespace voip_stack
}  // namespace esphome

#endif  // USE_ESP32
