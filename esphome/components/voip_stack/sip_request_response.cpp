// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#include "sip_transport.h"
#include "sip_message.h"

#include <cctype>
#include <cstring>

#if defined(USE_ESP32) && defined(USE_ESPHOME_VOIP_SIP_TRANSPORT)

#include "esphome/core/log.h"

namespace esphome {
namespace voip_stack {

static const char *const TAG = "voip_stack.sip";

bool SipTransport::send_request_(const std::string &method, const std::string &body) {
  SipRequestOptions options;
  return this->send_request_(method, body, options);
}

bool SipTransport::send_request_(const std::string &method, const std::string &body,
                                 const SipRequestOptions &options) {
  uint32_t ip = this->remote_ip_v4_.load(std::memory_order_acquire);
  uint16_t port =
      this->remote_sip_port_.load(std::memory_order_acquire);
  if (ip == 0 || port == 0 || this->call_id_.empty()) return false;
  std::string branch;
  if (!options.branch_override.empty()) {
    branch = options.branch_override;
  } else if (method == "INVITE") {
    if (this->branch_.empty())
      this->branch_ = "z9hG4bK" + make_token("");
    branch = this->branch_;
  } else if (method == "CANCEL") {
    if (this->branch_.empty())
      this->branch_ = "z9hG4bK" + make_token("");
    branch = this->branch_;
  } else {
    branch = "z9hG4bK" + make_token("");
  }
  std::string local_ip = "0.0.0.0";
  this->local_ip_for_peer_(ip, &local_ip);
  std::string request_uri = this->remote_target_uri_;
  if (request_uri.empty())
    request_uri = strip_angle_uri(this->remote_uri_);
  if (request_uri.empty()) {
    struct in_addr remote_address {};
    remote_address.s_addr = htonl(ip);
    char remote_ip[16];
    inet_ntoa_r(remote_address, remote_ip, sizeof(remote_ip));
    request_uri = "sip:voip@" + std::string(remote_ip);
  }
  // A confirmed dialog is retargeted by Contact. For UDP the Request-URI and
  // actual next hop must agree; retaining the original port here breaks peers
  // whose Contact listens on a different socket. TCP keeps using its existing
  // connection, so the parsed destination is intentionally UDP-only.
  if (!this->remote_sip_tcp_.load(std::memory_order_acquire)) {
    uint32_t target_ip = 0;
    uint16_t target_port = 0;
    if (sip_uri_ipv4_target(request_uri, &target_ip, &target_port)) {
      ip = target_ip;
      port = target_port;
    }
  }
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  std::string routes;
  if (this->active_account_ >= 0) {
    const auto &account = this->registration_.account(this->active_account_);
    // Initial requests use the configured PBX. Once confirmed, RFC 3261
    // section 12.2.1.1 routes through the dialog's Contact/Route set unless
    // an explicit outbound proxy remains the next hop. REGISTER is not a
    // permanent override of a confirmed dialog's remote target.
    if (this->remote_tag_.empty() || method == "CANCEL" || !account.config.proxy.empty()) {
      ip = account.target_ip;
      port = account.target_port;
    }
    if (this->dialog_route_count_ > 0) {
      const std::string first = strip_angle_uri(this->dialog_routes_[0]);
      uint32_t route_ip = 0; uint16_t route_port = 0;
      if (sip_uri_ipv4_target(first, &route_ip, &route_port)) { ip = route_ip; port = route_port; }
      const bool loose = first.find(";lr") != std::string::npos;
      for (size_t i = loose ? 0 : 1; i < this->dialog_route_count_; ++i)
        routes += "Route: " + this->dialog_routes_[i] + "\r\n";
      if (!loose) { routes += "Route: <" + request_uri + ">\r\n"; request_uri = first; }
    }
  }
#endif
  const char *transport =
      this->remote_sip_tcp_.load(std::memory_order_acquire) ? "TCP"
                                                            : "UDP";
  std::string msg = method + " " + request_uri + " SIP/2.0\r\n";
  msg += "Via: SIP/2.0/" + std::string(transport) + " " + local_ip +
         ":" + std::to_string(this->sip_port_) + ";branch=" + branch +
         ";rport\r\n";
  msg += "Max-Forwards: 70\r\n";
  msg += "From: " + this->local_uri_ + ";tag=" + this->local_tag_ +
         "\r\n";
  msg += "To: " + this->remote_uri_;
  if (!this->remote_tag_.empty())
    msg += ";tag=" + this->remote_tag_;
  msg += "\r\n";
  msg += "Call-ID: " + this->call_id_ + "\r\n";
  const uint32_t request_cseq =
      options.cseq_number == 0 ? this->cseq_++ : options.cseq_number;
  const std::string cseq_method =
      options.cseq_method.empty() ? method : options.cseq_method;
  msg += "CSeq: " + std::to_string(request_cseq) + " " + cseq_method +
         "\r\n";
  msg += "Contact: " +
         (this->local_contact_uri_.empty() ? this->local_uri_
                                           : this->local_contact_uri_) +
         "\r\n";
  msg += "User-Agent: ESPHome-VoIP-Stack-SIP\r\n";
  msg += "Allow: ACK, BYE, CANCEL, INVITE, OPTIONS, UPDATE, REFER, SUBSCRIBE\r\n";
  msg += "Supported: from-change\r\n";
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  msg += routes;
  if (this->active_account_ >= 0 && (!this->dialog_digest_.empty() || !this->dialog_proxy_digest_.empty())) {
    std::string authorization;
    if (method == "ACK" || method == "CANCEL") authorization = this->invite_authorization_;
    else {
      for (auto *digest : {&this->dialog_digest_, &this->dialog_proxy_digest_}) {
        if (digest->empty()) continue;
        const std::string header = digest->authorization(this->registration_.account(this->active_account_).config,
            method, request_uri, make_token("auth"), registration_hash_);
        if (header.empty()) return false;
        authorization += header;
      }
    }
    if (authorization.empty()) return false;
    if (method == "INVITE") this->invite_authorization_ = authorization;
    msg += authorization;
  }
#endif
  msg += options.extra_headers;
  if (!body.empty())
    msg += "Content-Type: " + std::string(options.content_type) + "\r\n";
  msg += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
  msg += body;
  if (options.formatted_request != nullptr)
    *options.formatted_request = msg;
  if (options.destination_ip != nullptr)
    *options.destination_ip = ip;
  if (options.destination_port != nullptr)
    *options.destination_port = port;
  if (method == "ACK" && options.remember_invite_ack) {
    this->remember_completed_invite_ack_(msg, ip, port);
  }
  const bool transaction_request =
      options.remember_transaction &&
      (method == "INVITE" || method == "CANCEL" || method == "BYE" ||
       method == "UPDATE" || method == "NOTIFY");
  const bool udp_transaction =
      transaction_request &&
      !this->remote_sip_tcp_.load(std::memory_order_acquire);
  const bool sent = this->send_sip_(msg, ip, port);
  if (sent || udp_transaction) {
    const SipEvent event = sip_event_from_method_(method);
    if (event != SipEvent::NONE)
      this->mark_sip_event_(event);
    if (transaction_request) {
      this->remember_udp_transaction_(method, msg, ip, port);
    }
  }
  if (!sent && udp_transaction) {
    ESP_LOGW(TAG,
             "SIP UDP %s initial send deferred to transaction retry",
             method.c_str());
  }
  return sent || udp_transaction;
}

bool SipTransport::send_invite_error_ack_(const std::string &response, const UdpTransaction &transaction,
                                         bool remember_ack, std::string *formatted_request) {
  return this->send_invite_transaction_request_("ACK", response, transaction, remember_ack, formatted_request);
}

bool SipTransport::send_invite_transaction_request_(const char *method, const std::string &response,
                                                   const UdpTransaction &transaction, bool remember_ack,
                                                   std::string *formatted_request) {
  // RFC 3261 sections 9.1, 17.1.1.3 and 22.1: ACK/CANCEL belong to the
  // original transaction. Reuse its wire URI, Via, Route and authorization,
  // including an already transformed strict route, and its original next hop.
  const bool ack_request = std::strcmp(method, "ACK") == 0;
  if (!ack_request && std::strcmp(method, "CANCEL") != 0) return false;
  const size_t headers_end = transaction.request.find("\r\n\r\n");
  if (transaction.empty() || headers_end == std::string::npos ||
      transaction.ip_v4 == 0 || transaction.port == 0) return false;
  const std::string original = transaction.request.substr(0, headers_end + 2);
  const size_t uri_end = original.find(' ', 7);
  if (original.rfind("INVITE ", 0) != 0 || uri_end == std::string::npos) return false;
  const std::string via = header_value(original, "Via");
  const std::string from = header_value(original, "From");
  const std::string to = header_value(ack_request ? response : original, "To");
  const std::string call_id = header_value(original, "Call-ID");
  const uint32_t sequence = cseq_number(header_value(original, "CSeq"));
  if (via.empty() || from.empty() || to.empty() || call_id.empty() || sequence == 0) return false;
  std::string control = std::string(method) + " " + original.substr(7, uri_end - 7) + " SIP/2.0\r\n";
  control += "Via: " + via + "\r\nFrom: " + from + "\r\nTo: " + to +
         "\r\nCall-ID: " + call_id + "\r\nCSeq: " + std::to_string(sequence) + " " + method + "\r\n";
  const std::string forwards = header_value(original, "Max-Forwards");
  control += "Max-Forwards: " + (forwards.empty() ? std::string("70") : forwards) + "\r\n";
  size_t pos = original.find("\r\n") + 2;
  while (pos < original.size()) {
    const size_t end = original.find("\r\n", pos);
    if (end == std::string::npos) break;
    const std::string line = original.substr(pos, end - pos);
    const size_t colon = line.find(':');
    if (colon != std::string::npos) {
      std::string name = trim_copy(line.substr(0, colon));
      for (char &ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      if (name == "route" || name == "authorization" || name == "proxy-authorization")
        control += line + "\r\n";
    }
    pos = end + 2;
  }
  control += "Content-Length: 0\r\n\r\n";
  if (formatted_request != nullptr) *formatted_request = control;
  if (ack_request && remember_ack) {
    this->remember_completed_invite_ack_(control, transaction.ip_v4, transaction.port);
    this->completed_invite_client_.udp = transaction.udp;
    // A non-2xx ACK belongs to the immutable original next hop, even if a
    // later Contact or route has already changed the active dialog target.
    this->completed_invite_client_.response_ip_v4 = transaction.ip_v4;
    this->completed_invite_client_.response_port = transaction.port;
  }
  const bool sent = transaction.udp
      ? this->send_sip_udp_bytes_(control.data(), control.size(), transaction.ip_v4, transaction.port)
      : this->send_sip_tcp_bytes_(control.data(), control.size());
  if (!ack_request && (sent || transaction.udp)) {
    this->remember_udp_transaction_(method, control, transaction.ip_v4, transaction.port);
    this->pending_cancel_.udp = transaction.udp;
    const SipEvent event = sip_event_from_method_(method);
    if (event != SipEvent::NONE) this->mark_sip_event_(event);
  }
  return sent || (!ack_request && transaction.udp);
}

bool SipTransport::send_connected_identity_update_() {
  if (this->dialog_originated_ || this->connected_identity_sent_ ||
      !this->peer_supports_from_change_ ||
      !this->media_active_.load(std::memory_order_acquire)) {
    return false;
  }
  const bool sent = this->send_request_("UPDATE", "");
  if (sent) {
    this->connected_identity_sent_ = true;
  }
  return sent;
}

std::string SipTransport::format_response_(
    uint16_t status, const char *reason, const std::string &via,
    const std::string &from, const std::string &to,
    const std::string &call_id, const std::string &cseq,
    const std::string &app_reason, const std::string &body,
    bool add_contact_ua, bool add_to_tag, bool stateless,
    int retry_after_seconds, int expires_seconds) {
  std::string msg =
      "SIP/2.0 " + std::to_string(status) + " " + reason + "\r\n";
  msg += "Via: " + via + "\r\n";
  msg += "From: " + from + "\r\n";
  msg += "To: " + to;
  if (add_to_tag && status != 100 && tag_from_header(to).empty()) {
    if (this->local_tag_.empty())
      this->local_tag_ = make_token("tag");
    msg += ";tag=" + this->local_tag_;
  }
  msg += "\r\n";
  msg += "Call-ID: " + call_id + "\r\n";
  msg += "CSeq: " + cseq + "\r\n";
  if (add_contact_ua) {
    msg += "Contact: " +
           (this->local_contact_uri_.empty() ? this->local_uri_
                                             : this->local_contact_uri_) +
           "\r\n";
    msg += "User-Agent: ESPHome-VoIP-Stack-SIP\r\n";
  }
  if (cseq_method(cseq) == "INVITE" && status > 100 && status < 300) {
    msg += "Supported: from-change\r\n";
  }
  const std::string clean_reason = sip_header_token(app_reason);
  if (!clean_reason.empty() && (!stateless || status >= 300)) {
    msg += "Reason: SIP;cause=" + std::to_string(status) +
           ";text=" + sip_quoted(clean_reason) + "\r\n";
  }
  if (status == 405 || (status == 200 && cseq_method(cseq) == "OPTIONS")) {
    msg += "Allow: ACK, BYE, CANCEL, INVITE, OPTIONS, UPDATE, REFER, SUBSCRIBE\r\n";
  }
  if (status == 489 || (status == 200 && cseq_method(cseq) == "OPTIONS"))
    msg += "Allow-Events: refer\r\n";
  if (status == 200 && cseq_method(cseq) == "OPTIONS") {
    msg += "Accept: application/sdp\r\nSupported: from-change\r\n";
  }
  if (retry_after_seconds >= 0) {
    msg += "Retry-After: " + std::to_string(retry_after_seconds) +
           "\r\n";
  }
  if (expires_seconds >= 0) msg += "Expires: " + std::to_string(expires_seconds) + "\r\n";
  if (!body.empty())
    msg += "Content-Type: application/sdp\r\n";
  msg += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
  msg += body;
  return msg;
}

bool SipTransport::send_response_(uint16_t status, const char *reason,
                                  const std::string &body,
                                  const std::string &app_reason) {
  const uint32_t ip = this->last_invite_peer_ip_v4_;
  const uint16_t port = this->last_invite_peer_port_;
  if (ip == 0 || port == 0 || this->last_invite_via_.empty())
    return false;
  const std::string msg = this->format_response_(
      status, reason,
      response_via_with_rport(this->last_invite_via_, ip, port),
      this->last_invite_from_, this->last_invite_to_, this->call_id_,
      this->last_invite_cseq_, app_reason, body, true, true, false, -1, -1);
  bool response_owned = false;
  if (status >= 200) {
    this->pending_provisional_response_.clear();
    this->last_invite_response_ = msg;
    this->remember_completed_response_(
        "Via: " + this->last_invite_via_ + "\r\nCall-ID: " +
            this->call_id_ + "\r\nCSeq: " + this->last_invite_cseq_ +
            "\r\n",
        ip, port, "INVITE", msg, true);
    response_owned = this->completed_invite_.awaiting_ack &&
                     this->completed_invite_.response == msg;
  } else {
    // Keep the latest provisional response before touching the socket. If the
    // local WiFi/lwIP TX pool is temporarily exhausted, the SIP task owns a
    // bounded retry and an INVITE retransmission can replay the same response.
    this->last_invite_response_ = msg;
    this->pending_provisional_response_.clear();
  }
  const bool sent = this->send_sip_(msg, ip, port);
  if (!sent && status < 200 &&
      !this->remote_sip_tcp_.load(std::memory_order_acquire)) {
    this->defer_udp_provisional_response_(msg, ip, port);
    response_owned = true;
  }
  if (!sent && !response_owned) return false;
  this->mark_sip_event_(SipEvent::RESPONSE, status);
  return true;
}

bool SipTransport::send_stateless_response_(
    const std::string &request, const sockaddr_in &src, uint16_t status,
    const char *reason, const std::string &app_reason,
    bool cache_transaction, int retry_after_seconds, const std::string &body, int expires_seconds) {
  const uint32_t ip = ntohl(src.sin_addr.s_addr);
  const uint16_t port = ntohs(src.sin_port);
  const std::string via = header_values(request, "Via");
  const std::string from = header_value(request, "From");
  const std::string to = header_value(request, "To");
  const std::string call_id = header_value(request, "Call-ID");
  const std::string cseq = header_value(request, "CSeq");
  if (via.empty() || from.empty() || to.empty() || call_id.empty() ||
      cseq.empty())
    return false;
  std::string response_to = to;
  const std::string method = cseq_method(cseq);
  if (cache_transaction && tag_from_header(response_to).empty()) {
    const std::string tag =
        (method == "INVITE" || this->local_tag_.empty())
            ? make_token("tag")
            : this->local_tag_;
    response_to += ";tag=" + tag;
  }
  const bool add_contact = (method == "UPDATE" || method == "REFER" || method == "SUBSCRIBE") &&
                           status >= 200 && status < 300;
  const std::string msg = this->format_response_(
      status, reason, response_via_with_rport(via, ip, port), from,
      response_to, call_id, cseq, app_reason, body, add_contact, false, true,
      retry_after_seconds, expires_seconds);

  bool response_owned = false;
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  cache_transaction = cache_transaction && (this->call_id_.empty() || this->call_id_ == call_id);
#endif
  if (cache_transaction && status >= 200) {
    this->remember_completed_response_(request, ip, port, method, msg, false);
    const CompletedServerTransaction &completed =
        method == "INVITE" ? this->completed_invite_
                           : this->completed_control_;
    response_owned = completed.udp && completed.response == msg;
  }
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  bool sent;
  if (this->dispatch_socket_ >= 0) {
    LockGuard send_lock(this->tcp_send_mutex_);
    sent = this->send_sip_tcp_record_(msg, this->dispatch_socket_);
  } else sent = this->send_sip_udp_bytes_(msg.data(), msg.size(), ip, port);
#else
  const bool sent = this->send_sip_(msg, ip, port);
#endif
  if (!sent && !response_owned) return false;
  this->mark_sip_event_(SipEvent::RESPONSE, status);
  return true;
}

}  // namespace voip_stack
}  // namespace esphome

#endif
