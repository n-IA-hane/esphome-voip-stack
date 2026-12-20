// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#include "sip_registration.h"
#ifdef USE_ESPHOME_VOIP_REGISTRATION

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <limits>

#include "sip_record.h"
#include "sip_uri_user.h"

namespace esphome::voip_stack {
namespace {
bool reached(uint32_t now, uint32_t deadline) { return static_cast<int32_t>(now - deadline) >= 0; }
std::string lower(std::string value) {
  for (char& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}
std::string trim(const std::string& s) {
  const size_t first = s.find_first_not_of(" \t");
  return first == std::string::npos ? "" : s.substr(first, s.find_last_not_of(" \t") - first + 1);
}
bool safe(const std::string& s, size_t max, bool empty = false) {
  if ((!empty && s.empty()) || s.size() > max) return false;
  for (unsigned char c : s)
    if (c < 32 || c == 127) return false;
  return true;
}
bool token_safe(const std::string& s, size_t max, bool empty = false) {
  return safe(s, max, empty) && s.find_first_of(" \t<>\"\\;,@/?#:") == std::string::npos;
}
std::string quote(const std::string& s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '\\' || c == '"') out += '\\';
    out += c;
  }
  return out + '"';
}
std::string_view header_view(std::string_view message, std::string_view name) {
  return sip_record_first(message, name);
}
std::string header(const std::string& message, const std::string& name) {
  return sip_record_unfold(sip_record_first(message, name));
}
bool decimal(std::string_view s, uint32_t* out) {
  if (s.empty()) return false;
  uint32_t value = 0;
  for (unsigned char c : s) {
    if (c < '0' || c > '9' || value > (std::numeric_limits<uint32_t>::max() - (c - '0')) / 10) return false;
    value = value * 10 + (c - '0');
  }
  *out = value;
  return true;
}
// Top Via tokens associate a rewritten binding with this response transaction.
std::string_view via_parameter(std::string_view via, std::string_view wanted) {
  via = via.substr(0, via.find(','));
  std::string_view result;
  bool found = false;
  size_t pos = via.find(';');
  while (pos != std::string_view::npos) {
    const auto end = via.find(';', ++pos);
    auto item = via.substr(pos, end == std::string_view::npos ? end : end - pos);
    const auto eq = item.find('=');
    auto name = item.substr(0, eq);
    const auto first = name.find_first_not_of(" \t\r\n");
    name = first == std::string_view::npos ? std::string_view{} :
        name.substr(first, name.find_last_not_of(" \t\r\n") - first + 1);
    bool same = name.size() == wanted.size();
    for (size_t n = 0; same && n < name.size(); ++n)
      same = std::tolower(static_cast<unsigned char>(name[n])) == wanted[n];
    if (same && eq != std::string_view::npos) {
      auto value = item.substr(eq + 1);
      const auto first_value = value.find_first_not_of(" \t\r\n");
      if (found) return {};  // Ambiguous duplicate transaction/mapping parameters.
      found = true;
      result = first_value == std::string_view::npos ? std::string_view{} :
          value.substr(first_value, value.find_last_not_of(" \t\r\n") - first_value + 1);
    }
    pos = end;
  }
  return result;
}
// Via's protocol and sent-by may carry legal SWS/LWS and token casing.
// Compare their normalized characters without allocating an unfolded record.
bool same_via_sent_by(std::string_view response, std::string_view request) {
  response = response.substr(0, response.find(';'));
  request = request.substr(0, request.find(';'));
  const auto next = [](std::string_view& value) {
    const auto start = value.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) { value = {}; return -1; }
    const int c = std::tolower(static_cast<unsigned char>(value[start]));
    value.remove_prefix(start + 1);
    return c;
  };
  while (true) {
    const int left = next(response), right = next(request);
    if (left != right) return false;
    if (left < 0) return true;
  }
}
uint32_t ipv4(std::string_view value) {
  uint32_t result = 0;
  for (unsigned part = 0; part < 4; ++part) {
    const auto dot = value.find('.');
    uint32_t octet = 0;
    if ((part == 3) != (dot == std::string_view::npos) ||
        !decimal(value.substr(0, dot), &octet) || octet > 255) return 0;
    result = (result << 8) | octet;
    if (dot != std::string_view::npos) value.remove_prefix(dot + 1);
  }
  return result;
}
bool private_ipv4(uint32_t ip) {
  return (ip >> 24) == 10 || (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8;
}
std::string observed_contact(const SipRegistration::Account& a) {
  char address[22];
  std::snprintf(address, sizeof(address), "%u.%u.%u.%u:%u",
                static_cast<unsigned>(a.observed_ip >> 24),
                static_cast<unsigned>((a.observed_ip >> 16) & 255),
                static_cast<unsigned>((a.observed_ip >> 8) & 255),
                static_cast<unsigned>(a.observed_ip & 255),
                static_cast<unsigned>(a.observed_port));
  return "sip:esphome-" + sip_uri_user_encode(a.config.id) + "@" + address + ";transport=udp";
}
bool observe_mapping(SipRegistration::Account& a, std::string_view message) {
  const auto via = header_view(message, "Via");
  const uint32_t address = ipv4(via_parameter(via, "received"));
  uint32_t port = 0;
  if ((address >> 24) == 0 || (address >> 24) >= 224 ||
      !decimal(via_parameter(via, "rport"), &port) || port == 0 || port > 65535) return false;
  // PJSUA's default avoids replacing a public Contact through a public server
  // with a private observation. Private registrar hairpins remain supported.
  const auto at = a.contact.find('@');
  const auto colon = a.contact.find(':', at == std::string::npos ? 0 : at);
  const uint32_t contact_ip = at == std::string::npos ? 0 :
      ipv4(std::string_view(a.contact).substr(at + 1, colon - at - 1));
  if (contact_ip && !private_ipv4(contact_ip) && !private_ipv4(a.target_ip) && private_ipv4(address)) return false;
  const bool changed = a.observed_ip != 0 && (a.observed_ip != address || a.observed_port != port);
  a.observed_ip = address;
  a.observed_port = port;
  return changed;
}
// Quoted commas and escaped quotes occur in Digest qop/opaque values.
std::string parameter(const std::string& source, const std::string& wanted, bool *present = nullptr) {
  if (present != nullptr) *present = false;
  size_t pos = 0;
  while (pos < source.size()) {
    while (pos < source.size() && (source[pos] == ',' || source[pos] == ';' || source[pos] == ' ')) ++pos;
    const size_t eq = source.find('=', pos);
    if (eq == std::string::npos) break;
    const std::string key = lower(trim(source.substr(pos, eq - pos)));
    if (key == wanted && present != nullptr) *present = true;
    pos = eq + 1;
    while (pos < source.size() && source[pos] == ' ') ++pos;
    std::string value;
    if (pos < source.size() && source[pos] == '"') {
      ++pos;
      bool closed = false;
      while (pos < source.size()) {
        char c = source[pos++];
        if (c == '"') {
          closed = true;
          break;
        }
        if (c == '\\' && pos < source.size()) c = source[pos++];
        value += c;
      }
      if (!closed) return "";
    } else {
      const size_t end = source.find_first_of(",;", pos);
      value = trim(source.substr(pos, end == std::string::npos ? end : end - pos));
      pos = end == std::string::npos ? source.size() : end;
    }
    if (key == wanted) {
      if (present != nullptr) *present = true;
      return value;
    }
    while (pos < source.size() && source[pos] != ',' && source[pos] != ';') ++pos;
  }
  return "";
}
template<typename Buffer> void append_address_of_record(Buffer &out, const SipAccountConfig &c) {
  out.append("sip:", 4);
  sip_append_uri_user(out, c.username);
  out.append("@", 1);
  out.append(c.domain.data(), c.domain.size());
}

bool contact_uri_equal(const std::string& left, const std::string& right) {
  // RFC 3261 19.1.4 preserves an explicit port/transport even at default values.
  auto split = [](const std::string& value, std::string* user, std::string* authority, std::string* params) {
    if (lower(value.substr(0, 4)) != "sip:" || value.find('?') != std::string::npos) return false;
    const auto at = value.find('@', 4);
    if (at == std::string::npos) return false;
    const auto semicolon = value.find(';', at);
    *user = value.substr(4, at - 4);
    *authority = lower(value.substr(at + 1, semicolon == std::string::npos ? semicolon : semicolon - at - 1));
    *params = semicolon == std::string::npos ? "" : value.substr(semicolon + 1);
    return true;
  };
  std::string lu, la, lp, ru, ra, rp;
  if (!split(left, &lu, &la, &lp) || !split(right, &ru, &ra, &rp) || lu != ru || la != ra) return false;
  for (const char* key : {"transport", "user", "ttl", "method", "maddr"})
    if (lower(parameter(lp, key)) != lower(parameter(rp, key))) return false;
  return true;
}

bool find_registered_contact(const std::string& message, const std::string& expected, std::string* expires) {
  bool found = false;
  sip_record_fields(message, "Contact", [&](std::string_view field) {
      const std::string values = sip_record_unfold(field);
      size_t first = 0;
      bool quoted = false, angle = false, escaped = false;
      for (size_t p = 0; p <= values.size(); ++p) {
        const char c = p == values.size() ? ',' : values[p];
        if (escaped) {
          escaped = false;
          continue;
        }
        if (quoted && c == '\\') {
          escaped = true;
          continue;
        }
        if (c == '"') quoted = !quoted;
        if (!quoted && c == '<') angle = true;
        if (!quoted && c == '>') angle = false;
        if (c != ',' || quoted || angle) continue;
        const std::string item = trim(values.substr(first, p - first));
        first = p + 1;
        size_t open, close;
        if (!sip_name_addr_bounds(item, open, close)) continue;
        std::string contact, parameters;
        if (open != std::string::npos && close != std::string::npos && close > open) {
          contact = item.substr(open + 1, close - open - 1);
          parameters = trim(item.substr(close + 1));
          if (!parameters.empty() && parameters.front() != ';') continue;
        } else if (open == std::string::npos && close == std::string::npos) {
          // Without angle brackets, semicolons delimit header parameters,
          // not URI parameters (RFC 3261 section 20).
          const auto semicolon = item.find(';');
          contact = trim(item.substr(0, semicolon));
          if (contact.find_first_of(" \t\"") != std::string::npos) continue;
          if (semicolon != std::string::npos) parameters = item.substr(semicolon);
        } else {
          continue;
        }
        if (contact_uri_equal(contact, expected)) {
          *expires = parameter(parameters, "expires");
          found = true;
          return false;
        }
      }
      return true;
  });
  return found;
}

bool find_registered_binding(const std::string &message, const SipRegistration::Account &account,
                             std::string *expires) {
  if (find_registered_contact(message, account.contact, expires)) return true;
  // Some registrars rewrite Contact to the received flow. This is binding
  // association, not URI equality: retain the strict RFC3261 comparator and
  // accept only our user/transport at the tuple reported by this transaction.
  const auto via = header_view(message, "Via");
  const auto address = via_parameter(via, "received");
  uint32_t port = 0;
  if (!ipv4(address) || !decimal(via_parameter(via, "rport"), &port) || port == 0 || port > 65535) return false;
  const auto at = account.contact.find('@');
  if (at == std::string::npos) return false;
  std::string mapped;
  mapped.reserve(at + address.size() + 22);
  mapped.append(account.contact.data(), at + 1);
  mapped.append(address.data(), address.size());
  mapped += ":" + std::to_string(port);
  const auto authority_end = mapped.size();
  mapped += account.config.tcp ? ";transport=tcp" : ";transport=udp";
  if (find_registered_contact(message, mapped, expires)) return true;
  if (account.config.tcp) return false;
  // A rewritten UDP binding may omit its default transport parameter.
  mapped.resize(authority_end);
  return find_registered_contact(message, mapped, expires);
}
}  // namespace

std::string SipAccountConfig::address_of_record() const {
  std::string result;
  append_address_of_record(result, *this);
  return result;
}

bool SipAccountConfig::valid() const {
  const bool valid_user = sip_valid_username(this->username);
  if (this->id.empty() || this->id.size() > 32 || this->id == "direct") return false;
#ifdef USE_VOIP_HA_AUTO_REGISTER
  if (!is_managed_account_id(this->id))
#endif
  {
    for (unsigned char c : this->id)
      if (!std::isalnum(c) && c != '_' && c != '-' && c != '.') return false;
  }
  return token_safe(this->registrar, 253) &&
         token_safe(this->domain, 253) && valid_user && safe(this->password, 128, true) &&
         safe(this->auth_username, 64, true) && token_safe(this->proxy, 253, true) && this->port != 0 &&
         this->proxy_port != 0 && this->expires >= 30 && this->expires <= 86400;
}

const char* registration_state_name(RegistrationState s) {
  switch (s) {
    case RegistrationState::DISABLED:
      return "disabled";
    case RegistrationState::REGISTERING:
      return "registering";
    case RegistrationState::REGISTERED:
      return "registered";
    case RegistrationState::UNREGISTERING:
      return "unregistering";
    case RegistrationState::RETRY:
      return "retry";
    default:
      return "failed";
  }
}

bool SipDigest::parse(const std::string& value, bool proxy_auth) {
  if (value.size() > 2048 || lower(value.substr(0, 7)) != "digest ") return false;
  SipDigest next;
  const std::string fields = value.substr(7);
  next.realm = parameter(fields, "realm");
  next.nonce = parameter(fields, "nonce");
  next.opaque = parameter(fields, "opaque");
  next.algorithm = parameter(fields, "algorithm");
  if (next.algorithm.empty()) next.algorithm = "MD5";
  const std::string alg = lower(next.algorithm);
  if (alg == "md5")
    next.algorithm = "MD5";
  else if (alg == "md5-sess")
    next.algorithm = "MD5-sess";
  else if (alg == "sha-256")
    next.algorithm = "SHA-256";
  else if (alg == "sha-256-sess")
    next.algorithm = "SHA-256-sess";
  else
    return false;
  bool qop_present = false;
  const std::string qops = lower(parameter(fields, "qop", &qop_present));
  if (qop_present) {
    size_t pos = 0;
    bool auth = false;
    while (pos <= qops.size()) {
      const size_t end = qops.find(',', pos);
      if (trim(qops.substr(pos, end == std::string::npos ? end : end - pos)) == "auth") auth = true;
      if (end == std::string::npos) break;
      pos = end + 1;
    }
    if (!auth) return false;
    next.qop = "auth";
  }
  if (!safe(next.realm, 256, true) || !safe(next.nonce, 512) || !safe(next.opaque, 512, true)) return false;
  next.proxy = proxy_auth;
  next.stale = lower(parameter(fields, "stale")) == "true";
  if (next.nonce == this->nonce) next.nonce_count = this->nonce_count;
  *this = std::move(next);
  return true;
}
bool SipDigest::parse_response(const std::string& message, bool proxy_auth) {
  const auto wanted = proxy_auth ? "Proxy-Authenticate" : "WWW-Authenticate";
  bool found = false;
  SipDigest best;
  sip_record_fields(message, wanted, [&](std::string_view field) {
    SipDigest candidate;
    if (candidate.parse(sip_record_unfold(field), proxy_auth) &&
        (!found || (candidate.algorithm.find("SHA-256") == 0 && best.algorithm.find("SHA-256") != 0))) {
      best = std::move(candidate);
      found = true;
    }
    return true;
  });
  if (found) {
    if (best.nonce == this->nonce) best.nonce_count = this->nonce_count;
    *this = std::move(best);
  }
  return found;
}

std::string SipDigest::authorization(const SipAccountConfig& c, const std::string& method,
                                     const std::string& target, const std::string& cnonce, Hash hash) {
  if (this->empty() || hash == nullptr || !safe(target, SIP_URI_BYTES)) return "";
  const std::string user = c.auth_username.empty() ? c.username : c.auth_username;
  const bool sess = this->algorithm.find("-sess") != std::string::npos;
  const std::string algorithm = this->algorithm.substr(0, this->algorithm.find("-sess"));
  std::string ha1 = hash(algorithm, user + ":" + this->realm + ":" + c.password);
  if (ha1.empty()) return "";
  if (sess) ha1 = hash(algorithm, ha1 + ":" + this->nonce + ":" + cnonce);
  const std::string ha2 = hash(algorithm, method + ":" + target);
  char nc[9];
  std::snprintf(nc, sizeof(nc), "%08x", static_cast<unsigned>(++this->nonce_count));
  const std::string response =
      hash(algorithm, ha1 + ":" + this->nonce + ":" +
                          (this->qop.empty() ? "" : std::string(nc) + ":" + cnonce + ":auth:") + ha2);
  if (response.empty()) return "";
  std::string result = this->proxy ? "Proxy-Authorization: Digest " : "Authorization: Digest ";
  result += "username=" + quote(user) + ", realm=" + quote(this->realm) + ", nonce=" + quote(this->nonce) +
            ", uri=" + quote(target) + ", response=" + quote(response) + ", algorithm=" + this->algorithm;
  if (!this->opaque.empty()) result += ", opaque=" + quote(this->opaque);
  if (!this->qop.empty())
    result += ", qop=auth, nc=" + std::string(nc) + ", cnonce=" + quote(cnonce);
  else if (sess)
    result += ", cnonce=" + quote(cnonce);
  return result + "\r\n";
}

int SipRegistration::find(const std::string& id) const {
  if (!this->initialized()) return -1;
  for (size_t i = 0; i < CAPACITY; ++i)
    if (this->accounts_[i].occupied && this->accounts_[i].config.id == id) return i;
  return -1;
}
std::string SipRegistration::token_() {
  return std::to_string(this->hooks_.random == nullptr ? 1 : this->hooks_.random()) + "-" +
         std::to_string(this->hooks_.random == nullptr ? 1 : this->hooks_.random());
}
bool SipRegistration::set_account(const SipAccountConfig& c, uint32_t now) {
  if (!this->initialized() || !c.valid()) return false;
  int i = this->find(c.id);
  if (i < 0)
    for (size_t slot = 0; slot < CAPACITY; ++slot)
      if (!this->accounts_[slot].occupied) {
        i = slot;
        break;
      }
  if (i < 0) return false;
  auto& a = this->accounts_[i];
  if (!a.retiring_contact.empty()) return false;
  const uint32_t revision = ++this->next_config_revision_;
  a = {};
  a.config_revision = revision;
  a.config = c;
  a.occupied = true;
  a.desired = c.enabled;
  a.call_id = "register-" + this->token_();
  a.tag = this->token_();
  a.next_ms = now;
  a.scheduled = a.desired;
  return true;
}
bool SipRegistration::remove_account(const std::string& id) {
  const int i = this->find(id);
  if (i < 0 || !this->accounts_[i].retiring_contact.empty()) return false;
  const uint32_t revision = ++this->next_config_revision_;
  this->accounts_[i] = {};
  this->accounts_[i].config_revision = revision;
  return true;
}
bool SipRegistration::request_registration(const std::string& id, bool on, uint32_t now) {
  const int i = this->find(id);
  if (i < 0) return false;
  auto& a = this->accounts_[i];
  // Do not abandon an in-flight non-INVITE transaction. Apply the intent when
  // its final response arrives, maintaining monotonic CSeq on this Call-ID.
  a.desired = on;
  if (a.pending && a.request_kind == RequestKind::KEEPALIVE) {
    a.pending = false;
    a.request_kind = RequestKind::REGISTRATION;
    a.request.clear();
  }
  if (!a.pending) {
    a.scheduled = true;
    a.next_ms = now;
    a.auth_attempts = 0;
    a.proxy_auth_attempts = 0;
  }
  return true;
}
bool SipRegistration::is_registered(const std::string& id) const {
  const int i = this->find(id);
  return i >= 0 && this->accounts_[i].bound && this->accounts_[i].desired;
}
void SipRegistration::state_(size_t i, RegistrationState state, uint16_t status) {
  auto& a = this->accounts_[i];
  const bool changed = a.state != state || a.last_status != status;
  a.state = state;
  a.last_status = status;
  if (changed && this->hooks_.notify != nullptr)
    this->hooks_.notify(this->hooks_.context, a.config.id, state, status);
}
void SipRegistration::retry_(size_t i, uint16_t status, uint32_t now, uint32_t delay_ms) {
  auto& a = this->accounts_[i];
  a.pending = false;
  a.request_kind = RequestKind::REGISTRATION;
  a.request.clear();
  a.auth_attempts = 0;
  a.proxy_auth_attempts = 0;
  a.failures = std::min<uint8_t>(a.failures + 1, 6);
  a.next_ms = now + (delay_ms ? delay_ms : std::min<uint32_t>(30000U << (a.failures - 1), 900000));
  a.scheduled = a.desired || !a.retiring_contact.empty();
  this->state_(i, a.desired ? RegistrationState::RETRY : RegistrationState::DISABLED, status);
}
bool SipRegistration::begin_(size_t i, uint32_t now) {
  auto& a = this->accounts_[i];
  const auto& c = a.config;
  if (this->hooks_.send == nullptr || this->hooks_.resolve == nullptr || this->hooks_.local_ip == nullptr)
    return false;
  if (a.target_ip == 0) {
    a.target_ip = this->hooks_.resolve(this->hooks_.context, i, c.proxy.empty() ? c.registrar : c.proxy);
    a.target_port = c.proxy.empty() ? c.port : c.proxy_port;
  }
  if (a.target_ip == RESOLUTION_PENDING) {
    a.target_ip = 0;
    a.resolving = true;
    a.scheduled = false;
    return false;
  }
  if (a.target_ip == 0) {
    this->retry_(i, 503, now);
    return false;
  }
  const std::string local_ip = this->hooks_.local_ip(this->hooks_.context, a.target_ip);
  if (local_ip.empty() || local_ip == "0.0.0.0") {
    // Restored lines can start before the interface has IPv4. Recheck the
    // local address on the worker's timer without consuming a SIP retry.
    if (a.desired && a.cseq == 0 && a.failures == 0) {
      a.next_ms = now + 1000;
      a.scheduled = true;
      return false;
    }
    this->retry_(i, 503, now);
    return false;
  }
  const std::string contact = "sip:esphome-" + sip_uri_user_encode(c.id) + "@" + local_ip + ":" + std::to_string(this->hooks_.local_port) +
              ";transport=" + (c.tcp ? "tcp" : "udp");
  if (c.tcp || a.contact.empty()) a.contact = contact;
  else if (a.desired && a.observed_ip == 0 && a.retiring_contact.empty() && a.contact != contact) {
    // RFC 3581 is optional. Without an observed mapping our Contact belongs to
    // the local interface and must follow its address, preserving the same
    // targeted retirement used for a proven NAT mapping change.
    a.retiring_contact = std::move(a.contact);
    a.contact = contact;
  }
  const bool retiring = !a.retiring_contact.empty();
  a.request_kind = retiring ? RequestKind::RETIREMENT : RequestKind::REGISTRATION;
  a.branch = "z9hG4bK" + this->token_();
  ++a.cseq;
  a.requested_expires = !retiring && a.desired ? c.expires : 0;
  if (retiring) a.bound = false;
  const std::string& request_contact = retiring ? a.retiring_contact : a.contact;
  const std::string registrar_uri = "sip:" + c.registrar + ":" + std::to_string(c.port);
  const auto aor = c.address_of_record();
  std::string message =
      "REGISTER " + registrar_uri + " SIP/2.0\r\nVia: SIP/2.0/" + (c.tcp ? "TCP" : "UDP") + " " + local_ip +
      ":" + std::to_string(this->hooks_.local_port) + ";branch=" + a.branch + ";rport\r\n" +
      "Max-Forwards: 70\r\nFrom: <" + aor + ">;tag=" + a.tag + "\r\nTo: <" + aor + ">\r\n" +
      "Call-ID: " + a.call_id + "\r\nCSeq: " + std::to_string(a.cseq) + " REGISTER\r\n" + "Contact: <" +
      request_contact + ">;expires=" + std::to_string(a.requested_expires) + "\r\n" +
      "Expires: " + std::to_string(a.requested_expires) + "\r\nUser-Agent: ESPHome-VoIP-Stack"
#ifdef USE_ESPHOME_VOIP_CALLER_IMAGES
      " Call-Info-Icon/1"
#endif
      "\r\n";
  for (auto* digest : {&a.digest, &a.proxy_digest}) {
    if (digest->empty()) continue;
    const std::string authorization =
        digest->authorization(c, "REGISTER", registrar_uri, this->token_(), this->hooks_.hash);
    if (authorization.empty()) {
      this->retry_(i, 401, now);
      return false;
    }
    message += authorization;
  }
  message += "Content-Length: 0\r\n\r\n";
  a.request = std::move(message);
  a.interval_ms = 500;
  a.next_ms = now + 500;
  a.deadline_ms = now + 32000;
  a.pending = true;
  a.scheduled = false;
  if (!a.desired || !a.bound)
    this->state_(i, a.desired ? RegistrationState::REGISTERING : RegistrationState::UNREGISTERING, 0);
  if (!this->hooks_.send(this->hooks_.context, i, std::string_view(a.request.data(), a.request.size()), a.target_ip, a.target_port, c.tcp)) {
    // A record rejected by the transport is not an outstanding transaction.
    // RFC 3261 section 17.1.2.2 terminates on transport error, without Timer F.
    this->retry_(i, 503, now);
    return false;
  }
  return true;
}
bool SipRegistration::begin_keepalive_(size_t i, uint32_t now) {
  auto& a = this->accounts_[i];
  const auto& c = a.config;
  if (this->hooks_.send == nullptr || this->hooks_.local_ip == nullptr) return false;
  const std::string local_ip = this->hooks_.local_ip(this->hooks_.context, a.target_ip);
  if (local_ip.empty() || local_ip == "0.0.0.0") return false;
  a.registration_next_ms = a.next_ms;
  char branch[30];
  const unsigned first = this->hooks_.random == nullptr ? 1 : this->hooks_.random();
  const unsigned second = this->hooks_.random == nullptr ? 1 : this->hooks_.random();
  std::snprintf(branch, sizeof(branch), "z9hG4bK%u-%u", first, second);
  a.branch.assign(branch);
  ++a.cseq;
  // Retain this existing transaction buffer between healthy keepalives,
  // including PSRAM builds. No additional packet store or task is created.
  a.request.erase(0, a.request.size());
  auto append = [&a](std::string_view value) { a.request.append(value.data(), value.size()); };
  char number[11];
  append("OPTIONS sip:"); append(c.registrar); append(":");
  std::snprintf(number, sizeof(number), "%u", c.port); append(number);
  append(" SIP/2.0\r\nVia: SIP/2.0/"); append(c.tcp ? "TCP" : "UDP"); append(" ");
  append(local_ip); append(":");
  std::snprintf(number, sizeof(number), "%u", this->hooks_.local_port); append(number);
  append(";branch="); append(a.branch); append(";rport\r\nMax-Forwards: 70\r\nFrom: <");
  append_address_of_record(a.request, c); append(">;tag="); append(a.tag);
  append("\r\nTo: <"); append_address_of_record(a.request, c);
  append(">\r\nCall-ID: "); append(a.call_id); append("\r\nCSeq: ");
  std::snprintf(number, sizeof(number), "%u", static_cast<unsigned>(a.cseq)); append(number);
  append(" OPTIONS\r\n");
  append("Content-Length: 0\r\n\r\n");
  a.pending = true;
  a.request_kind = RequestKind::KEEPALIVE;
  a.interval_ms = 500;
  a.next_ms = now + 500;
  a.deadline_ms = now + 32000;
  if (this->hooks_.send(this->hooks_.context, i, std::string_view(a.request.data(), a.request.size()), a.target_ip, a.target_port, c.tcp)) return true;
  a.pending = false;
  a.request_kind = RequestKind::REGISTRATION;
  a.request.clear();
  return this->begin_(i, now);
}
void SipRegistration::tick(uint32_t now) {
  if (!this->initialized()) return;
  for (size_t i = 0; i < CAPACITY; ++i) {
    auto& a = this->accounts_[i];
    if (!a.occupied) continue;
    if (a.bound && reached(now, a.binding_expires_ms)) {
      a.bound = false;
      if (a.desired && a.pending) {
        this->state_(i, RegistrationState::REGISTERING, 0);
      } else if (a.desired && a.state == RegistrationState::RETRY && this->hooks_.notify != nullptr) {
        // A failed refresh can leave the line usable until this instant.
        // Report the loss of its binding while retaining the last SIP status.
        this->hooks_.notify(this->hooks_.context, a.config.id, a.state, a.last_status);
      }
    }
    if (a.pending && a.request_kind == RequestKind::KEEPALIVE &&
        (!a.bound || !a.desired || reached(now, a.registration_next_ms))) {
      a.pending = false;
      a.request_kind = RequestKind::REGISTRATION;
      a.request.clear();
      a.next_ms = a.registration_next_ms;
    }
    if (a.pending) {
      if (reached(now, a.deadline_ms)) {
        const auto kind = a.request_kind;
        if (kind != RequestKind::KEEPALIVE) this->retry_(i, 408, now);
        else {
          a.pending = false;
          a.request_kind = RequestKind::REGISTRATION;
          a.request.erase(0, a.request.size());
          a.next_ms = a.registration_next_ms;
          if (kind == RequestKind::KEEPALIVE) this->begin_(i, now);
        }
        continue;
      }
      if (!a.config.tcp && reached(now, a.next_ms)) {
        if (!this->hooks_.send(this->hooks_.context, i, std::string_view(a.request.data(), a.request.size()),
                              a.target_ip, a.target_port, false)) {
          const auto kind = a.request_kind;
          if (kind != RequestKind::KEEPALIVE) this->retry_(i, 503, now);
          else {
            a.pending = false;
            a.request_kind = RequestKind::REGISTRATION;
            a.request.erase(0, a.request.size());
            a.next_ms = a.registration_next_ms;
            if (kind == RequestKind::KEEPALIVE) this->begin_(i, now);
          }
          continue;
        }
        a.interval_ms = std::min<uint32_t>(a.interval_ms * 2, 4000);
        a.next_ms = now + a.interval_ms;
      }
    } else if (a.scheduled && reached(now, a.next_ms)) this->begin_(i, now);
    else if (a.bound && a.desired && a.state == RegistrationState::REGISTERED && this->keepalive_interval_ms_ &&
             reached(now, a.keepalive_next_ms)) this->begin_keepalive_(i, now);
  }
}
bool SipRegistration::next_deadline(uint32_t now, uint32_t* remaining) const {
  if (!this->initialized()) return false;
  bool found = false;
  uint32_t best = 0;
  for (size_t i = 0; i < CAPACITY; ++i) {
    const auto& a = this->accounts_[i];
    if (!a.occupied) continue;
    if (a.bound) {
      const uint32_t expiry = reached(now, a.binding_expires_ms) ? 0 : a.binding_expires_ms - now;
      if (!found || expiry < best) best = expiry;
      found = true;
      if (a.desired && !a.pending && a.state == RegistrationState::REGISTERED && this->keepalive_interval_ms_) {
        const uint32_t keepalive = reached(now, a.keepalive_next_ms) ? 0 : a.keepalive_next_ms - now;
        best = std::min(best, keepalive);
      }
    }
    if (!a.pending && !a.scheduled) continue;
    const uint32_t deadline = a.pending && a.config.tcp ? a.deadline_ms : a.next_ms;
    uint32_t delta = reached(now, deadline) ? 0 : deadline - now;
    if (a.pending) delta = std::min(delta, reached(now, a.deadline_ms) ? 0U : a.deadline_ms - now);
    if (a.request_kind == RequestKind::KEEPALIVE)
      delta = std::min(delta, reached(now, a.registration_next_ms) ? 0U : a.registration_next_ms - now);
    if (!found || delta < best) best = delta;
    found = true;
  }
  if (found) *remaining = best;
  return found;
}
bool SipRegistration::handle_response(const std::string& message, uint32_t ip, uint16_t port, bool tcp,
                                      int flow_index, uint32_t now) {
  if (!this->initialized()) return false;
  if (message.rfind("SIP/2.0 ", 0) != 0) return false;
  const auto sequence = sip_record_first(message, "CSeq");
  const auto separator = sequence.find_first_of(" \t\r\n");
  if (separator == std::string_view::npos) return false;
  const auto method_start = sequence.find_first_not_of(" \t\r\n", separator);
  if (method_start == std::string_view::npos) return false;
  const auto method = sequence.substr(method_start);
  if (method != "REGISTER" && method != "OPTIONS") return false;
  const auto id = header_view(message, "Call-ID");
  for (size_t i = 0; i < CAPACITY; ++i) {
    auto& a = this->accounts_[i];
    if (!a.occupied || id != std::string_view(a.call_id)) continue;
    uint32_t cseq = 0;
    if (!a.pending || a.target_ip != ip || a.target_port != port || a.config.tcp != tcp ||
        (tcp && flow_index != static_cast<int>(i)) ||
        !decimal(sequence.substr(0, separator), &cseq) || cseq != a.cseq ||
        method != (a.request_kind == RequestKind::KEEPALIVE ? "OPTIONS" : "REGISTER") ||
        via_parameter(header_view(message, "Via"), "branch") != std::string_view(a.branch)) return true;
    const auto response_via = header_view(message, "Via");
    const auto request_via = header_view(std::string_view(a.request.data(), a.request.size()), "Via");
    if (!same_via_sent_by(response_via, request_via)) return true;
    uint32_t status = 0;
    if (message.size() < 12 || !decimal(message.substr(8, 3), &status) || status < 100 || status > 699)
      return true;
    if (status < 200) {
      a.next_ms = now + 4000;
      a.interval_ms = 4000;
      return true;
    }
    const auto completed_kind = a.request_kind;
    a.pending = false;
    a.request_kind = RequestKind::REGISTRATION;
    if (completed_kind == RequestKind::KEEPALIVE) {
      a.request.erase(0, a.request.size());
      a.next_ms = a.registration_next_ms;
      a.keepalive_next_ms = now + this->keepalive_interval_ms_;
      // A final keepalive response proves reachability, not capabilities or
      // REGISTER renewal. Only a correlated observed mapping can require rebind.
      if (observe_mapping(a, message)) {
        if (!a.config.tcp) {
          auto contact = observed_contact(a);
          if (contact != a.contact) {
            a.retiring_contact = std::move(a.contact);
            a.contact = std::move(contact);
          }
        }
        this->begin_(i, now);
      }
      return true;
    }
    a.request.clear();
    if (status == 401 || status == 407) {
      SipDigest challenge;
      uint8_t& attempts = status == 401 ? a.auth_attempts : a.proxy_auth_attempts;
      if (!challenge.parse_response(message, status == 407) || (++attempts > (challenge.stale ? 3 : 2))) {
        uint32_t retry = 0;
        decimal(header(message, "Retry-After"), &retry);
        // Stop this digest exchange, then retry the still-enabled line using
        // the existing backoff. Remote account policy can change independently
        // of local credentials; each later attempt gets a fresh bounded budget.
        this->retry_(i, status, now, std::min<uint32_t>(retry, 86400) * 1000);
        return true;
      }
      (status == 401 ? a.digest : a.proxy_digest) = std::move(challenge);
      this->begin_(i, now);
      return true;
    }
    if (status == 423) {
      uint32_t minimum = 0;
      if (decimal(header(message, "Min-Expires"), &minimum) && minimum > a.config.expires &&
          minimum <= 86400) {
        a.config.expires = minimum;
        this->begin_(i, now);
        return true;
      }
    }
    if (status >= 200 && status < 300) {
      if (completed_kind == RequestKind::RETIREMENT) {
        std::string expires;
        const bool present = find_registered_contact(message, a.retiring_contact, &expires);
        uint32_t granted = 0;
        if (present && (expires.empty() || !decimal(expires, &granted) || granted != 0)) {
          this->retry_(i, 502, now);
          return true;
        }
        a.retiring_contact.clear();
        a.bound = false;
        a.negotiated_expires = 0;
        a.auth_attempts = 0;
        a.proxy_auth_attempts = 0;
        a.failures = 0;
        if (a.desired) this->begin_(i, now);
        else {
          a.scheduled = false;
          this->state_(i, RegistrationState::DISABLED, status);
        }
        return true;
      }
      uint32_t expires = a.requested_expires;
      // Require our Contact in a successful registration response. A generic
      // Expires header must not accidentally acknowledge another binding.
      std::string contact_expires;
      const bool own_contact = find_registered_binding(message, a, &contact_expires);
      if (a.requested_expires > 0 && !own_contact) {
        this->retry_(i, 502, now);
        return true;
      }
      if (own_contact) {
        const std::string& value = contact_expires;
        if (!value.empty()) {
          if (!decimal(value, &expires)) {
            this->retry_(i, 502, now);
            return true;
          }
        } else {
          const std::string common = header(message, "Expires");
          if (!common.empty() && !decimal(common, &expires)) {
            this->retry_(i, 502, now);
            return true;
          }
        }
      }
      if (expires > 86400) expires = 86400;
      a.negotiated_expires = expires;
      a.failures = 0;
      a.auth_attempts = 0;
      a.proxy_auth_attempts = 0;
      a.retiring_contact.clear();
      observe_mapping(a, message);
      a.bound = expires > 0;
      a.keepalive_next_ms = now + this->keepalive_interval_ms_;
      a.binding_expires_ms = now + expires * 1000;
      a.binding_ip = a.target_ip;
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
      if (a.bound && a.desired && this->hooks_.binding_accepted != nullptr)
        this->hooks_.binding_accepted(this->hooks_.context, i, now);
#endif
      if (a.desired != (a.requested_expires > 0)) {
        a.scheduled = true;
        a.next_ms = now;
        this->state_(i, expires > 0 ? RegistrationState::REGISTERED : RegistrationState::DISABLED, status);
      } else if (a.desired && expires > 0) {
        this->state_(i, RegistrationState::REGISTERED, status);
        const uint32_t jitter =
            this->hooks_.random == nullptr ? 0 : this->hooks_.random() % (expires * 50 + 1);
        a.next_ms = now + std::max<uint32_t>(1000, expires * 800 - jitter);
        a.scheduled = true;
      } else {
        this->state_(i, RegistrationState::DISABLED, status);
        a.scheduled = a.desired;
        a.next_ms = now + 1000;
      }
      // Retire our old URI before publishing the new one: some registrars
      // remove every binding with this Call-ID on a targeted unregister.
      if (!a.config.tcp && a.bound && a.desired && a.observed_ip) {
        auto contact = observed_contact(a);
        if (contact != a.contact) {
          a.retiring_contact = std::move(a.contact);
          a.contact = std::move(contact);
          this->begin_(i, now);
        }
      }
      return true;
    }
    uint32_t retry = 0;
    decimal(header(message, "Retry-After"), &retry);
    this->retry_(i, status, now, std::min<uint32_t>(retry, 86400) * 1000);
    return true;
  }
  return method != "OPTIONS";
}
void SipRegistration::connection_lost(size_t i, uint32_t now) {
  if (!this->initialized() || i >= CAPACITY || !this->accounts_[i].occupied) return;
  const bool healthy = this->accounts_[i].state == RegistrationState::REGISTERED;
  this->accounts_[i].target_ip = 0;
  this->retry_(i, 503, now);
  if (healthy && this->accounts_[i].desired) this->accounts_[i].next_ms = now;
}
void SipRegistration::resolution_complete(size_t i, uint32_t ip, uint32_t now, bool obsolete) {
  if (!this->initialized() || i >= CAPACITY || !this->accounts_[i].occupied || !this->accounts_[i].resolving) return;
  auto& a = this->accounts_[i];
  a.resolving = false;
  if (!obsolete && ip == 0) {
    this->retry_(i, 503, now);
    return;
  }
  a.target_ip = obsolete ? 0 : ip;
  a.scheduled = true;
  a.next_ms = now;
}
int SipRegistration::match_incoming(const std::string& user, uint32_t ip, bool tcp, int flow_index) const {
  if (!this->initialized()) return -1;
  // The bound signaling peer identifies the line, so a PBX may address it by
  // extension or text name. A target that names a line (its Contact user or its
  // account username) selects only that line: a disabled or unbound line never
  // lends its calls, or its answer policy, to a neighbour. Without a named line
  // the call belongs to the peer's only usable line; several are ambiguous.
  // An account-owned TCP flow still belongs to its account.
  int named = -1, any = -1;
  unsigned named_usable = 0, any_usable = 0;
  bool names_a_line = false;
  for (size_t i = 0; i < CAPACITY; ++i) {
    const auto& a = this->accounts_[i];
    if (!a.occupied) continue;
    const bool usable = a.desired && a.bound && a.binding_ip == ip &&
                        (!tcp || flow_index < 0 || flow_index == static_cast<int>(i));
    const bool names = user == "esphome-" + a.config.id || user == a.config.username;
    names_a_line = names_a_line || names;
    if (!usable) continue;
    any = static_cast<int>(i);
    ++any_usable;
    if (names) {
      named = static_cast<int>(i);
      ++named_usable;
    }
  }
  if (names_a_line) return named_usable == 1 ? named : -1;
#ifdef USE_VOIP_HA_AUTO_REGISTER
  // A stale Contact for a removed managed line is not a generic PBX alias.
  if (user.compare(0, 8, "esphome-") == 0 && is_managed_account_id(std::string_view(user).substr(8))) return -1;
#endif
  return any_usable == 1 ? any : -1;
}
}  // namespace esphome::voip_stack
#endif
