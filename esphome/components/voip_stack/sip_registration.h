// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#include "esphome/core/defines.h"
#ifdef USE_ESPHOME_VOIP_REGISTRATION

#include <array>
#include <cstdint>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#ifdef USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
#include "sip_signaling_string.h"
#endif

#ifndef VOIP_REGISTRATION_CAPACITY
#define VOIP_REGISTRATION_CAPACITY 2
#endif

namespace esphome::voip_stack {
#ifdef USE_VOIP_HA_AUTO_REGISTER
// These are stable provisioning IDs, independent of registration pool slots.
// The colon is reserved exclusively for managed lines, never a manual ID.
inline constexpr size_t MANAGED_ACCOUNT_LIMIT = 4;
inline constexpr size_t managed_account_index(std::string_view id) {
  if (id == "ha") return 0;
  if (id.size() == 4 && id.substr(0, 3) == "ha:" && id[3] >= '2' && id[3] <= '4')
    return id[3] - '1';
  return MANAGED_ACCOUNT_LIMIT;
}
inline constexpr bool is_managed_account_id(std::string_view id) {
  return managed_account_index(id) < MANAGED_ACCOUNT_LIMIT;
}
#endif

#ifdef USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
using RegistrationMessage = SipSignalingString;
#else
using RegistrationMessage = std::string;
#endif

// REGISTER owns a binding, never a call/dialog or a media lifecycle.
struct SipAccountConfig {
  std::string id, registrar, domain, username, password, auth_username, proxy;
  uint16_t port{5060}, proxy_port{5060};
  uint32_t expires{3600};
  bool tcp{false}, enabled{true};
  bool allow_paging_auto_answer{false};
  bool valid() const;
  std::string address_of_record() const;
  bool same_settings(const SipAccountConfig &other) const {
    return this->id == other.id && this->registrar == other.registrar && this->domain == other.domain &&
        this->username == other.username && this->password == other.password &&
        this->auth_username == other.auth_username && this->proxy == other.proxy &&
        this->port == other.port && this->proxy_port == other.proxy_port &&
        this->expires == other.expires && this->tcp == other.tcp && this->enabled == other.enabled &&
        this->allow_paging_auto_answer == other.allow_paging_auto_answer;
  }
};

// Immutable YAML baseline. Strings and rows have firmware lifetime in Flash;
// runtime account state and persisted overrides continue to own their values.
struct SipAccountConfigView {
  const char *id, *registrar, *domain, *username, *password, *auth_username, *proxy;
  uint16_t port, proxy_port;
  uint32_t expires;
  bool tcp, enabled;
  bool allow_paging_auto_answer{false};

  SipAccountConfig materialize() const {
    return {id, registrar, domain, username, password, auth_username, proxy,
            port, proxy_port, expires, tcp, enabled, allow_paging_auto_answer};
  }
};

enum class RegistrationState : uint8_t { DISABLED, REGISTERING, REGISTERED, UNREGISTERING, RETRY, FAILED };
const char* registration_state_name(RegistrationState state);

struct SipDigest {
  using Hash = std::string (*)(const std::string& algorithm, const std::string& input);
  std::string realm, nonce, opaque, algorithm{"MD5"}, qop;
  uint32_t nonce_count{0};
  bool proxy{false}, stale{false};
  bool parse(const std::string& header, bool proxy_auth);
  bool parse_response(const std::string& message, bool proxy_auth);
  std::string authorization(const SipAccountConfig& account, const std::string& method,
                            const std::string& uri, const std::string& cnonce, Hash hash);
  bool empty() const { return this->nonce.empty(); }
};

class SipRegistration {
 public:
  static constexpr size_t CAPACITY = VOIP_REGISTRATION_CAPACITY;
  static_assert(CAPACITY >= 1 && CAPACITY <= 4, "Registration capacity must be between one and four");
  enum class RequestKind : uint8_t { REGISTRATION, RETIREMENT, KEEPALIVE };
  struct Hooks {
    void* context{nullptr};
    bool (*send)(void*, size_t, std::string_view, uint32_t, uint16_t, bool){nullptr};
    uint32_t (*resolve)(void*, size_t, const std::string&){nullptr};
    std::string (*local_ip)(void*, uint32_t){nullptr};
    void (*notify)(void*, const std::string&, RegistrationState, uint16_t){nullptr};
    uint32_t (*random)(){nullptr};
    SipDigest::Hash hash{nullptr};
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
    void (*binding_accepted)(void *, size_t, uint32_t){nullptr};
#endif
    uint16_t local_port{5060};
  };
  struct Account {
#ifdef USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
    static void *operator new[](size_t bytes, const std::nothrow_t &) noexcept {
      return RAMAllocator<uint8_t>(RAMAllocator<uint8_t>::ALLOC_EXTERNAL).allocate(bytes);
    }
    static void operator delete[](void *pointer) noexcept {
      RAMAllocator<uint8_t>().deallocate(static_cast<uint8_t *>(pointer), 0);
    }
    static void operator delete[](void *pointer, const std::nothrow_t &) noexcept { operator delete[](pointer); }
#endif
    SipAccountConfig config;
    uint32_t config_revision{0};
    RegistrationState state{RegistrationState::DISABLED};
    SipDigest digest, proxy_digest;
    std::string call_id, tag, branch, contact;
    // One prior generated URI, retained until its separate unregister transaction succeeds.
    std::string retiring_contact;
    RegistrationMessage request;
    uint32_t cseq{0}, target_ip{0}, next_ms{0}, deadline_ms{0}, interval_ms{500}, negotiated_expires{0},
        requested_expires{0};
    uint32_t binding_expires_ms{0}, binding_ip{0};
    uint32_t keepalive_next_ms{0}, registration_next_ms{0}, observed_ip{0};
    uint16_t observed_port{0};
    uint16_t target_port{0}, last_status{0};
    uint8_t auth_attempts{0}, proxy_auth_attempts{0}, failures{0};
    bool occupied{false}, desired{false}, pending{false}, scheduled{false}, resolving{false}, bound{false};
    RequestKind request_kind{RequestKind::REGISTRATION};
  };

  bool initialized() const {
#ifdef USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
    return this->accounts_ != nullptr;
#else
    return true;
#endif
  }
  void set_hooks(const Hooks& hooks) { this->hooks_ = hooks; }
  void set_keepalive_interval(uint32_t milliseconds) { this->keepalive_interval_ms_ = milliseconds; }
  int find(const std::string& id) const;
  bool set_account(const SipAccountConfig& config, uint32_t now);
  bool remove_account(const std::string& id);
  bool request_registration(const std::string& id, bool enabled, uint32_t now);
  bool is_registered(const std::string& id) const;
  void tick(uint32_t now);
  bool next_deadline(uint32_t now, uint32_t* remaining) const;
  bool handle_response(const std::string& message, uint32_t source_ip, uint16_t source_port, bool tcp,
                       int flow_index, uint32_t now);
  void connection_lost(size_t index, uint32_t now);
  static constexpr uint32_t RESOLUTION_PENDING = UINT32_MAX;
  void resolution_complete(size_t index, uint32_t ip, uint32_t now, bool obsolete = false);
  int match_incoming(const std::string& to_user, uint32_t source_ip, bool tcp, int flow_index) const;
  const Account& account(size_t index) const { return this->accounts_[index]; }
  Account& account(size_t index) { return this->accounts_[index]; }

 protected:
#ifdef USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
  // Stable slots are borrowed by MWI until transport destruction after join.
  std::unique_ptr<Account[]> accounts_{new (std::nothrow) Account[CAPACITY]{}};
#else
  std::array<Account, CAPACITY> accounts_{};
#endif
  Hooks hooks_{};
  uint32_t next_config_revision_{0};
  uint32_t keepalive_interval_ms_{15000};
  bool begin_(size_t index, uint32_t now);
  bool begin_keepalive_(size_t index, uint32_t now);
  void retry_(size_t index, uint16_t status, uint32_t now, uint32_t delay_ms = 0);
  void state_(size_t index, RegistrationState state, uint16_t status);
  std::string token_();
};

}  // namespace esphome::voip_stack
#endif
