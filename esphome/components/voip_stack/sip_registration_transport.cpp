// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#include "sip_transport.h"
#if defined(USE_ESP32) && defined(USE_ESPHOME_VOIP_SIP_TRANSPORT) && defined(USE_ESPHOME_VOIP_REGISTRATION)
#include <esp_system.h>
#include <lwip/dns.h>
#include <lwip/tcpip.h>
#include <mbedtls/md.h>

#include <algorithm>
#include <cstring>

#include "esphome/core/hal.h"
#include "sip_message.h"
#include "sip_record.h"

namespace esphome::voip_stack {
namespace {
// lwIP may complete a lookup after the transport has stopped. These bounded
// contexts therefore have static lifetime; the guarded owner is detached at
// stop, and a generation prevents a removed/reconfigured account receiving an
// earlier lookup. No lookup ever waits inside the SIP task.
struct RegistrationDnsContext {
  SipTransport* owner{nullptr};
  void (*wake)(SipTransport*){nullptr};
  char hostname[254]{};
  uint32_t generation{0}, request_generation{0}, result_ip{0};
  bool pending{false}, ready{false}, obsolete{false};
};
std::array<RegistrationDnsContext, SipRegistration::CAPACITY> dns_contexts;
StaticSemaphore_t dns_mutex_storage;
SemaphoreHandle_t dns_mutex{nullptr};

void registration_dns_found(const char*, const ip_addr_t* address, void* arg) {
  auto& ctx = *static_cast<RegistrationDnsContext*>(arg);
  xSemaphoreTake(dns_mutex, portMAX_DELAY);
  ctx.pending = false;
  if (ctx.owner != nullptr) {
    ctx.result_ip = address != nullptr && IP_IS_V4(address) ? ntohl(ip4_addr_get_u32(ip_2_ip4(address))) : 0;
    ctx.obsolete = ctx.request_generation != ctx.generation;
    ctx.ready = true;
    // This callback runs under lwIP's TCPIP core lock. Publish to the component
    // owner only: BSD socket calls here would recursively acquire that lock.
    ctx.wake(ctx.owner);
  }
  xSemaphoreGive(dns_mutex);
}

void registration_dns_start(void* arg) {
  auto& ctx = *static_cast<RegistrationDnsContext*>(arg);
  xSemaphoreTake(dns_mutex, portMAX_DELAY);
  const bool current = ctx.owner != nullptr && ctx.request_generation == ctx.generation;
  xSemaphoreGive(dns_mutex);
  if (!current) {
    registration_dns_found(nullptr, nullptr, arg);
    return;
  }
  ip_addr_t result;
  const err_t error =
      dns_gethostbyname_addrtype(ctx.hostname, &result, registration_dns_found, arg, LWIP_DNS_ADDRTYPE_IPV4);
  if (error == ERR_OK)
    registration_dns_found(ctx.hostname, &result, arg);
  else if (error != ERR_INPROGRESS)
    registration_dns_found(ctx.hostname, nullptr, arg);
}
}  // namespace

void SipTransport::initialize_registration() {
  if (dns_mutex == nullptr) dns_mutex = xSemaphoreCreateMutexStatic(&dns_mutex_storage);
  xSemaphoreTake(dns_mutex, portMAX_DELAY);
  for (auto& ctx : dns_contexts) {
    ++ctx.generation;
    ctx.owner = this;
    ctx.ready = false;
    ctx.wake = [](SipTransport* owner) {
      if (owner->registration_wake_callback_ != nullptr)
        owner->registration_wake_callback_(owner->registration_context_, owner);
    };
  }
  xSemaphoreGive(dns_mutex);
  SipRegistration::Hooks hooks;
  hooks.context = this;
  hooks.send = registration_send_view_;
  hooks.resolve = registration_resolve_;
  hooks.local_ip = registration_local_ip_;
  hooks.notify = registration_notify_;
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
  hooks.binding_accepted = registration_binding_accepted_;
#endif
  hooks.random = esp_random;
  hooks.hash = registration_hash_;
  hooks.local_port = this->sip_port_;
  this->registration_.set_hooks(hooks);
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
  SipMwi::Hooks events;
  events.context = this; events.send = registration_send_view_; events.reply = registration_mwi_reply_;
  events.local_ip = registration_local_ip_; events.random = esp_random;
  events.hash = registration_hash_; events.local_port = this->sip_port_;
#ifdef USE_ESPHOME_VOIP_MWI
  events.notify = registration_mwi_notify_;
#endif
#ifdef USE_ESPHOME_VOIP_BLF
  events.notify_blf = registration_blf_notify_;
#endif
  this->mwi_.set_hooks(events);
  if (!this->mwi_.initialized()) ESP_LOGE("voip_stack.mwi", "Subscription pool allocation failed");
#endif
}



#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
void SipTransport::registration_binding_accepted_(void *context, size_t index, uint32_t now) {
  auto *self = static_cast<SipTransport *>(context);
  self->mwi_.on_registration_accepted(index, self->registration_.account(index), now);
}
void SipTransport::pump_registration_mwi_(uint32_t now) {
  for (size_t i = 0; i < SipRegistration::CAPACITY; ++i) {
    const auto &account = this->registration_.account(i);
#ifdef USE_ESPHOME_VOIP_MWI
    this->mwi_.update_registered_account(i, account, now);
#endif
#ifdef USE_ESPHOME_VOIP_BLF
    this->mwi_.update_blf_account(i, account, now);
#endif

  }
  this->mwi_.tick(now);
}
bool SipTransport::registration_mwi_reply_(void *ctx, const std::string &message, uint32_t ip, uint16_t port,
                                          bool tcp, int) {
  auto *self = static_cast<SipTransport *>(ctx);
  if (!tcp) return self->send_sip_udp_bytes_(message.data(), message.size(), ip, port);
  LockGuard send_lock(self->tcp_send_mutex_);
  return self->send_sip_tcp_record_(message, self->dispatch_socket_);
}
#ifdef USE_ESPHOME_VOIP_MWI
void SipTransport::registration_mwi_notify_(void *ctx, const MessageWaitingState &state) {
  auto *self = static_cast<SipTransport *>(ctx);
  const int index = self->registration_.find(state.account_id);
  if (index >= 0 && self->message_waiting_callback_ != nullptr)
    self->message_waiting_callback_(self->registration_context_, self, static_cast<size_t>(index));
}
bool SipTransport::copy_message_waiting_slot(size_t index, MessageWaitingState *state) {
  if (state == nullptr || index >= SipRegistration::CAPACITY) return false;
  LockGuard lock(this->dialog_mutex_); *state = this->mwi_.state(index); return !state->account_id.empty();
}
bool SipTransport::get_message_waiting(const std::string &id, MessageWaitingState *state, const std::string &preferred) {
  if (state == nullptr) return false;
  LockGuard lock(this->dialog_mutex_);
  int index = this->registration_.find(id);
  if (id.empty()) {
    int first = -1, waiting = -1, selected = -1;
    for (size_t i = 0; i < SipRegistration::CAPACITY; ++i) {
      const auto &account = this->registration_.account(i);
      const auto &mailbox = this->mwi_.state(i);
      if (!account.occupied || !mailbox.available || mailbox.account_id != account.config.id) continue;
      if (first < 0) first = i;
      if (waiting < 0 && mailbox.waiting) waiting = i;
      if (account.config.id == preferred) selected = i;
    }
    index = selected >= 0 && this->mwi_.state(selected).waiting ? selected :
        waiting >= 0 ? waiting : selected >= 0 ? selected : first;
  }
  if (index < 0 || (!id.empty() && this->mwi_.state(index).account_id != id)) return false;
  *state = this->mwi_.state(index); return true;
}
bool SipTransport::has_waiting_messages(const std::string &id) {
  LockGuard lock(this->dialog_mutex_);
  for (size_t i = 0; i < SipRegistration::CAPACITY; ++i) {
    const auto &account = this->registration_.account(i);
    const auto &state = this->mwi_.state(i);
    if (account.occupied && (id.empty() || id == account.config.id) && state.account_id == account.config.id &&
        state.available && state.waiting) return true;
  }
  return false;
}
#endif
#endif


#ifdef USE_ESPHOME_VOIP_BLF
bool SipTransport::configure_blf(uint8_t capacity, BlfCallback callback) {
  LockGuard lock(this->dialog_mutex_);
  if (!this->mwi_.configure_blf(capacity)) return false;
  this->blf_callback_ = callback;
  return true;
}
bool SipTransport::set_blf_watches(const std::vector<BlfWatchConfig> &watches) {
  LockGuard lock(this->dialog_mutex_);
  bool all_accounts_found = true;
  size_t resolved_count = 0;
  for (size_t i = 0; i < watches.size(); ++i) {
    const auto &watch = watches[i];
    const int owner_index = this->registration_.find(watch.account_id);
    if (watch.contact_id.empty() || !sip_valid_contact_identity(watch.contact_id)) return false;
    for (size_t j = 0; j < i; ++j)
      if (watches[j].contact_id == watch.contact_id && watches[j].account_id == watch.account_id) return false;
    const auto normalized = sip_normalize_dial_target(watch.target, SIP_URI_BYTES);
    if (normalized.empty()) return false;
    if (owner_index < 0) {
      all_accounts_found = false;
      continue;
    }
    if (++resolved_count > this->mwi_.blf_capacity()) return false;
    if (sip_target_uri(normalized, this->registration_.account(owner_index).config.domain).empty()) return false;
  }
  const uint32_t now = millis();
  for (size_t slot = 0; slot < this->mwi_.blf_capacity(); ++slot) {
    if (!this->mwi_.blf_watch_requested(slot)) continue;
    bool retained = false;
    const auto *state = this->mwi_.blf_state(slot);
    for (const auto &watch : watches)
      retained |= state != nullptr && watch.contact_id == state->contact_id && watch.account_id == state->account_id &&
                  this->registration_.find(watch.account_id) >= 0;
    if (!retained) this->mwi_.clear_blf_watch(slot, now);
  }
  for (const auto &watch : watches) {
    const int owner_index = this->registration_.find(watch.account_id);
    if (owner_index < 0) continue;
    size_t slot = 0;
    while (slot < this->mwi_.blf_capacity()) {
      const auto *state = this->mwi_.blf_state(slot);
      if (this->mwi_.blf_watch_requested(slot) && state != nullptr &&
          state->contact_id == watch.contact_id && state->account_id == watch.account_id) break;
      ++slot;
    }
    if (slot == this->mwi_.blf_capacity()) {
      slot = 0;
      while (slot < this->mwi_.blf_capacity() && this->mwi_.blf_watch_requested(slot)) ++slot;
    }
    if (slot == this->mwi_.blf_capacity()) return false;
    const size_t account_index = static_cast<size_t>(owner_index);
    const auto &account = this->registration_.account(account_index);
    const std::string target = sip_target_uri(watch.target, account.config.domain);
    if (!this->mwi_.set_blf_watch(slot, account_index, account, watch.contact_id, target, now)) return false;
  }
  this->wake_sip_task_();
  // Account creation triggers another contact sync. Known accounts must remain
  // watched while an unrelated directory row waits for its account to exist.
  return all_accounts_found;
}
template<typename Result> bool SipTransport::copy_blf_state_(std::string_view id, Result *out, std::string_view account) {
  if (out == nullptr) return false;
  LockGuard lock(this->dialog_mutex_);
  const BlfStateInfo *found = nullptr;
  bool requested = false;
  for (size_t slot = 0; slot < this->mwi_.blf_capacity(); ++slot) {
    const auto *state = this->mwi_.blf_state(slot);
    if (state != nullptr && state->contact_id == id && (account.empty() || state->account_id == account)) {
      const bool current_requested = this->mwi_.blf_watch_requested(slot);
      if (found != nullptr && requested && current_requested) return false;
      if (found != nullptr && requested && !current_requested) continue;
      if (found != nullptr && !requested && !current_requested && found->account_id != state->account_id) return false;
      found = state;
      requested = current_requested;
    }
  }
  if (found == nullptr) return false;
  *out = *found;
  return true;
}
bool SipTransport::get_blf_state(std::string_view id, BlfStatus *out, std::string_view account) {
  return this->copy_blf_state_(id, out, account);
}
bool SipTransport::get_blf_info(std::string_view id, BlfStateInfo *out, std::string_view account) {
  return this->copy_blf_state_(id, out, account);
}
bool SipTransport::copy_blf_slot(size_t index, BlfStateInfo *out) {
  if (out == nullptr) return false;
  LockGuard lock(this->dialog_mutex_);
  const auto *state = this->mwi_.blf_state(index);
  if (state == nullptr || state->contact_id.empty()) return false;
  *out = *state; return true;
}
void SipTransport::registration_blf_notify_(void *context, const BlfStateInfo &state) {
  auto *self = static_cast<SipTransport *>(context);
  if (self->blf_callback_ == nullptr) return;
  for (size_t slot = 0; slot < self->mwi_.blf_capacity(); ++slot) {
    const auto *current = self->mwi_.blf_state(slot);
    if (current == &state) {
      self->blf_callback_(self->registration_context_, self, slot); return;
    }
  }
}
#endif

std::string SipTransport::registration_hash_(const std::string& algorithm, const std::string& input) {
  const auto type = algorithm == "MD5"       ? MBEDTLS_MD_MD5
                    : algorithm == "SHA-256" ? MBEDTLS_MD_SHA256
                                             : MBEDTLS_MD_NONE;
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(type);
  if (info == nullptr) return "";
  unsigned char digest[MBEDTLS_MD_MAX_SIZE];
  if (mbedtls_md(info, reinterpret_cast<const unsigned char*>(input.data()), input.size(), digest) != 0)
    return "";
  static constexpr char HEX[] = "0123456789abcdef";
  std::string result;
  result.reserve(mbedtls_md_get_size(info) * 2);
  for (size_t i = 0; i < mbedtls_md_get_size(info); ++i) {
    result += HEX[digest[i] >> 4];
    result += HEX[digest[i] & 15];
  }
  return result;
}

uint32_t SipTransport::registration_resolve_(void* owner, size_t index, const std::string& host) {
  in_addr address{};
  if (inet_aton(host.c_str(), &address) != 0) return ntohl(address.s_addr);
  if (index >= dns_contexts.size() || host.size() >= sizeof(dns_contexts[0].hostname)) return 0;
  auto& ctx = dns_contexts[index];
  xSemaphoreTake(dns_mutex, portMAX_DELAY);
  if (ctx.owner != owner) {
    xSemaphoreGive(dns_mutex);
    return 0;
  }
  if (ctx.pending) {
    xSemaphoreGive(dns_mutex);
    return SipRegistration::RESOLUTION_PENDING;
  }
  std::memcpy(ctx.hostname, host.c_str(), host.size() + 1);
  ctx.request_generation = ctx.generation;
  ctx.pending = true;
  ctx.ready = false;
  xSemaphoreGive(dns_mutex);
  if (tcpip_try_callback(registration_dns_start, &ctx) != ERR_OK) {
    xSemaphoreTake(dns_mutex, portMAX_DELAY);
    ctx.pending = false;
    xSemaphoreGive(dns_mutex);
    return 0;
  }
  return SipRegistration::RESOLUTION_PENDING;
}

void SipTransport::invalidate_registration_dns_(size_t index) {
  if (dns_mutex == nullptr || index >= dns_contexts.size()) return;
  xSemaphoreTake(dns_mutex, portMAX_DELAY);
  ++dns_contexts[index].generation;
  dns_contexts[index].ready = false;
  xSemaphoreGive(dns_mutex);
}
void SipTransport::cancel_registration_dns_() {
  if (dns_mutex == nullptr) return;
  xSemaphoreTake(dns_mutex, portMAX_DELAY);
  for (auto& ctx : dns_contexts)
    if (ctx.owner == this) {
      ctx.owner = nullptr;
      ++ctx.generation;
      ctx.ready = false;
    }
  xSemaphoreGive(dns_mutex);
}
void SipTransport::pump_registration_dns_() {
  xSemaphoreTake(dns_mutex, portMAX_DELAY);
  for (size_t i = 0; i < dns_contexts.size(); ++i) {
    auto& ctx = dns_contexts[i];
    if (ctx.owner != this || !ctx.ready) continue;
    this->registration_.resolution_complete(i, ctx.result_ip, millis(), ctx.obsolete);
    ctx.ready = false;
  }
  xSemaphoreGive(dns_mutex);
}

std::string SipTransport::registration_local_ip_(void* ctx, uint32_t ip) {
  std::string result;
  static_cast<SipTransport*>(ctx)->local_ip_for_peer_(ip, &result);
  return result;
}
void SipTransport::registration_notify_(void* ctx, const std::string& id, RegistrationState state,
                                        uint16_t status) {
  auto* self = static_cast<SipTransport*>(ctx);
  if (self->registration_callback_ != nullptr)
    self->registration_callback_(self->registration_context_, id, state, status);
}

bool SipTransport::registration_send_view_(void* ctx, size_t index, std::string_view message, uint32_t ip,
                                      uint16_t port, bool tcp) {
  auto* self = static_cast<SipTransport*>(ctx);
  if (!tcp) return self->send_sip_udp_bytes_(message.data(), message.size(), ip, port);
  auto& flow = self->registration_flows_[index];
  LockGuard send_lock(self->tcp_send_mutex_);
  const int socket = flow.socket.load(std::memory_order_acquire);
  if (socket >= 0 && !flow.close_requested.load(std::memory_order_acquire))
    return self->send_sip_tcp_record_(message.data(), message.size(), socket);
  LockGuard pending_lock(self->tcp_tx_pending_mutex_);
  if (!flow.pending.empty()) return false;
  flow.pending.assign(message.data(), message.size());
  if (flow.connecting_socket < 0) {
    flow.target_ip.store(ip, std::memory_order_release);
    flow.target_port.store(port, std::memory_order_release);
    flow.connect_requested.store(true, std::memory_order_release);
  }
  self->wake_sip_task_();
  return true;
}

std::array<SipTransport::SipTcpFlow*, 3 + SipRegistration::CAPACITY> SipTransport::signaling_flows_() {
  std::array<SipTcpFlow*, 3 + SipRegistration::CAPACITY> result{};
  result[0] = &this->tcp_flow_;
  result[1] = this->refer_dialog_ ? &this->refer_dialog_->tcp_flow_ : nullptr;
  result[2] = &this->inbound_tcp_flow_;
  for (size_t i = 0; i < SipRegistration::CAPACITY; ++i) result[3 + i] = &this->registration_flows_[i];
  return result;
}

int SipTransport::registration_flow_index_(const SipTcpFlow* flow) const {
  for (size_t i = 0; i < SipRegistration::CAPACITY; ++i)
    if (flow == &this->registration_flows_[i]) return i;
  return -1;
}
int SipTransport::registration_socket_index_(int socket) const {
  if (socket < 0) return -1;
  for (size_t i = 0; i < SipRegistration::CAPACITY; ++i)
    if (socket == this->registration_flows_[i].socket.load(std::memory_order_acquire)) return i;
  return -1;
}
bool SipTransport::account_in_use_(int i) const {
  return i >= 0 && (this->active_account_ == i || this->next_account_ == i ||
                    (this->refer_dialog_ && this->refer_dialog_->active_account_ == i) ||
                    this->terminal_transaction_pending_locked_());
}
void SipTransport::retire_registration_flow_(size_t index) {
  // Retire only records owned by the failed/replaced account generation.
  // close_tcp_flow_ also runs before a new connect and must preserve its record.
  auto& flow = this->registration_flows_[index];
  LockGuard send_lock(this->tcp_send_mutex_);
  flow.connect_requested.store(false, std::memory_order_release);
  flow.close_requested.store(true, std::memory_order_release);
  flow.clear_tx();
  LockGuard pending_lock(this->tcp_tx_pending_mutex_);
  flow.pending.clear();
}
bool SipTransport::set_account(const SipAccountConfig& config, AccountCommit commit, void* context) {
  LockGuard lock(this->dialog_mutex_);
  const int i = this->registration_.find(config.id);
  if (!config.valid()) return false;
#ifdef USE_VOIP_HA_AUTO_REGISTER
  if (is_managed_account_id(config.id)) {
    if (i >= 0 && this->registration_.account(i).config.same_settings(config) &&
        this->registration_.account(i).desired == config.enabled &&
        !this->managed_updates_[managed_account_index(config.id)])
      return commit == nullptr || commit(context, config.id, &config);
    return this->queue_managed_account_(config, false, commit, context);
  }
#endif
  if (this->account_in_use_(i) || (i >= 0 && !this->registration_subscriptions_retired_(i))) return false;
  // Retire a registered binding explicitly before replacing credentials or
  // registrar. A successful unregister leaves the same slot reusable.
  if (i >= 0) {
    const auto &account = this->registration_.account(i);
    if (account.bound || account.pending || account.resolving || !account.retiring_contact.empty()) return false;
    // An unbound RETRY is only a scheduled future attempt. Its generation can
    // be retired below, including queued TCP/DNS state, after persistence has
    // accepted the replacement. Do not require a FAILED state which ordinary
    // authentication rejection no longer enters.
  }
  if (i < 0) {
#ifdef USE_VOIP_HA_AUTO_REGISTER
    if (!this->account_slot_available_(config.id, false)) return false;
#else
    size_t occupied = 0;
    for (size_t j = 0; j < SipRegistration::CAPACITY; ++j)
      if (this->registration_.account(j).occupied) ++occupied;
    if (occupied == SipRegistration::CAPACITY) return false;
#endif
  }
  if (commit != nullptr && !commit(context, config.id, &config)) return false;
#ifdef USE_ESPHOME_VOIP_MWI
  if (i >= 0) this->mwi_.invalidate_account(i);
#endif
#ifdef USE_ESPHOME_VOIP_BLF
  if (i >= 0) this->mwi_.invalidate_blf_account(i);
#endif
  if (i >= 0) this->retire_registration_flow_(i);
  if (i >= 0) this->invalidate_registration_dns_(i);
  const bool result = this->registration_.set_account(config, millis());
  this->wake_sip_task_();
  return result;
}
bool SipTransport::remove_account(const std::string& id, AccountCommit commit, void* context, bool allow_missing) {
  LockGuard lock(this->dialog_mutex_);
  const int i = this->registration_.find(id);
#ifdef USE_VOIP_HA_AUTO_REGISTER
  if (is_managed_account_id(id) && (i >= 0 || this->managed_updates_[managed_account_index(id)])) {
    SipAccountConfig removal; removal.id = id;
    return this->queue_managed_account_(removal, true, commit, context);
  }
#endif
  if (i < 0) return allow_missing && commit != nullptr && commit(context, id, nullptr);
  if (this->account_in_use_(i) || !this->registration_subscriptions_retired_(i) || this->registration_.account(i).pending ||
      this->registration_.account(i).bound || !this->registration_.account(i).retiring_contact.empty())
    return false;
  if (commit != nullptr && !commit(context, id, nullptr)) return false;
#ifdef USE_ESPHOME_VOIP_MWI
  this->mwi_.invalidate_account(i);
#endif
#ifdef USE_ESPHOME_VOIP_BLF
  this->mwi_.invalidate_blf_account(i);
#endif
  const bool result = this->registration_.remove_account(id);
  this->invalidate_registration_dns_(i);
  this->retire_registration_flow_(i);
  this->wake_sip_task_();
  return result;
}
#ifdef USE_VOIP_HA_AUTO_REGISTER
bool SipTransport::account_slot_available_(const std::string &id, bool after_removals) const {
  // Reserve the primary HA slot even before its first configuration arrives.
  // Count each other identity exactly once, including queued creations.
  size_t reserved = id == "ha" ? 0 : 1;
  for (size_t i = 0; i < SipRegistration::CAPACITY; ++i) {
    const auto &account = this->registration_.account(i);
    if (!account.occupied || account.config.id == "ha" || account.config.id == id) continue;
    const size_t key = managed_account_index(account.config.id);
    if (after_removals && key < MANAGED_ACCOUNT_LIMIT && this->managed_updates_[key] &&
        this->managed_updates_[key]->removing) continue;
    ++reserved;
  }
  for (const auto &other : this->managed_updates_)
    if (other && !other->removing && other->config.id != id && other->config.id != "ha" &&
        this->registration_.find(other->config.id) < 0) ++reserved;
  return reserved < SipRegistration::CAPACITY;
}

bool SipTransport::queue_managed_account_(const SipAccountConfig &config, bool removing,
                                         AccountCommit commit, void *context) {
  const size_t key = managed_account_index(config.id);
  if (key >= MANAGED_ACCOUNT_LIMIT || !this->registration_.initialized()) return false;
  auto &slot = this->managed_updates_[key];
  if (!removing && !this->account_slot_available_(config.id, true)) return false;
  if (!slot) slot.reset(new (std::nothrow) ManagedAccountUpdate());
  if (!slot) return false;
  auto &update = *slot;
  update.config = config;
  // Only the authenticated private HA provisioning owner reaches this path.
  // Its bound registrar peer may request paging without changing global AA.
  if (!removing) update.config.allow_paging_auto_answer = true;
  update.commit = commit;
  update.context = context;
  update.removing = removing;
  update.desired = !removing && config.enabled;
  this->wake_sip_task_();
  return true;
}

size_t SipTransport::ready_managed_account_() const {
  for (size_t key = 0; key < this->managed_updates_.size(); ++key) {
    const auto &update = this->managed_updates_[key];
    if (!update) continue;
    const int index = this->registration_.find(update->config.id);
    if (this->account_in_use_(index)) continue;
    if (index < 0 && !update->removing &&
        !this->account_slot_available_(update->config.id, false) &&
        this->account_slot_available_(update->config.id, true)) continue;
    if (!update->retiring || index < 0) return key;
    const auto &old = this->registration_.account(index);
    if (old.config_revision != update->retiring_revision || old.desired) return key;
    if (old.pending || old.scheduled || old.resolving) continue;
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
    if (!this->mwi_.account_retired(index, true)) continue;
#endif
    return key;
  }
  return MANAGED_ACCOUNT_LIMIT;
}

void SipTransport::notify_managed_account_main_loop_() {
  // Coalesce onto the same application-context handoff already used by DNS.
  // Waiting calls and REGISTER transactions do not cause application wakeups.
  if (this->registration_wake_callback_ != nullptr && this->ready_managed_account_() < MANAGED_ACCOUNT_LIMIT)
    this->registration_wake_callback_(this->registration_context_, this);
}

void SipTransport::pump_managed_account_(uint32_t now) {
  const size_t key = this->ready_managed_account_();
  if (key >= MANAGED_ACCOUNT_LIMIT) return;
  auto &slot = this->managed_updates_[key];
  auto &update = *slot;
  const int index = this->registration_.find(update.config.id);
  // An earlier removal can fail at its persistence boundary. Never commit
  // a replacement to flash without a slot for its live registration.
  if (index < 0 && !update.removing && !this->account_slot_available_(update.config.id, false)) {
    ESP_LOGE("voip_stack.registration", "Managed account has no free registration slot");
    slot.reset();
    return;
  }
  if (index >= 0) {
    auto &old = this->registration_.account(index);
    if (!update.retiring) {
      if (!update.removing && old.config.same_settings(update.config) && old.desired == update.desired) {
        if (update.commit != nullptr && !update.commit(update.context, update.config.id, &update.config))
          ESP_LOGE("voip_stack.registration", "Managed account persistence failed");
        slot.reset();
        return;
      }
      if (old.bound || old.pending || !old.retiring_contact.empty()) {
        update.retiring_revision = old.config_revision;
        update.restore_registration = old.desired;
        update.retiring = true;
        this->registration_.request_registration(update.config.id, false, now);
        return;
      }
    } else if (old.config_revision == update.retiring_revision) {
      if (old.desired) {
        this->registration_.request_registration(update.config.id, false, now);
        return;
      }
      if (old.pending || old.scheduled || old.resolving) return;
      this->managed_retirement_status_.store(old.last_status, std::memory_order_relaxed);
      if (old.last_status >= 300)
        ESP_LOGW("voip_stack.registration", "Retiring managed account after unregister status %u; old remote lease may expire later",
                 static_cast<unsigned>(old.last_status));
    } else {
      // The original generation was removed by another accepted operation.
      // Re-evaluate the latest record rather than touching a reused slot.
      update.retiring = false;
      return;
    }
  }
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
  if (index >= 0 && !this->mwi_.account_retired(index, true)) return;
#endif
  if (update.commit != nullptr &&
      !update.commit(update.context, update.config.id, update.removing ? nullptr : &update.config)) {
    ESP_LOGE("voip_stack.registration", "Managed account persistence failed; current configuration retained");
    if (index >= 0 && update.retiring && update.restore_registration)
      this->registration_.request_registration(update.config.id, true, now);
    slot.reset();
    return;
  }
  if (index >= 0) {
#ifdef USE_ESPHOME_VOIP_MWI
    this->mwi_.invalidate_account(index);
#endif
#ifdef USE_ESPHOME_VOIP_BLF
    this->mwi_.invalidate_blf_account(index);
#endif
    this->invalidate_registration_dns_(index);
    this->retire_registration_flow_(index);
  }
  const std::string id = update.config.id;
  // A register/unregister command received while queued changes only the
  // live intent. The persisted enabled flag remains the provisioned one.
  update.config.enabled = update.desired;
  const bool applied = update.removing ? (index < 0 || this->registration_.remove_account(id)) :
                                       this->registration_.set_account(update.config, now);
  slot.reset();
  if (!applied) {
    ESP_LOGE("voip_stack.registration", "Managed account could not acquire a registration slot");
    return;
  }
  // A new generation starts genuinely unbound. This is local retirement after
  // the old unregister transaction completed, not a fabricated remote ACK.
  this->registration_notify_(this, id, RegistrationState::DISABLED, 0);
}
#endif

bool SipTransport::register_account(const std::string& id, bool enabled) {
  LockGuard lock(this->dialog_mutex_);
  const int i = this->registration_.find(id);
#ifdef USE_VOIP_HA_AUTO_REGISTER
  const size_t key = managed_account_index(id);
  if (key < MANAGED_ACCOUNT_LIMIT && this->managed_updates_[key]) {
    auto &update = *this->managed_updates_[key];
    if (!update.removing) update.desired = enabled;
    if (i < 0) return !update.removing;
    if (update.retiring && update.retiring_revision == this->registration_.account(i).config_revision) {
      // Preserve the latest explicit intent if saving the replacement fails.
      update.restore_registration = enabled;
      return true;
    }
    if (enabled) return !update.removing;
  }
#endif
  if (i < 0) return false;
  const bool result = this->registration_.request_registration(id, enabled, millis());
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
  this->mwi_.update_registered_account(i, this->registration_.account(i), millis());
#endif
  this->wake_sip_task_();
  return result;
}
size_t SipTransport::get_account_summaries(SipAccountSummaries &out, SipAccountRegistrars *registrars) const {
  out.fill({});
  LockGuard lock(this->dialog_mutex_);
  if (!this->registration_.initialized()) return 0;
  size_t count = 0;
  for (size_t i = 0; i < SipRegistration::CAPACITY; ++i) {
    const auto &account = this->registration_.account(i);
    if (!account.occupied) continue;
    if (registrars != nullptr) (*registrars)[count] = account.config.registrar;
    auto &line = out[count++];
    account.config.id.copy(line.account_id, sizeof(line.account_id) - 1);
    account.config.username.copy(line.username, sizeof(line.username) - 1);
    line.registered = account.bound && account.desired;
    line.state = account.state;
    line.status_code = account.last_status;
  }
  return count;
}
bool SipTransport::get_account_snapshot(const std::string &id, SipAccountSnapshot *out) {
  if (out == nullptr) return false;
  LockGuard lock(this->dialog_mutex_);
  const int index = this->registration_.find(id);
  if (index < 0) return false;
  const auto &account = this->registration_.account(index);
  out->config = account.config;
  out->revision = account.config_revision;
  out->registered = account.bound && account.desired;
  return true;
}

bool SipTransport::is_registered(const std::string& id) {
  LockGuard lock(this->dialog_mutex_);
  return this->registration_.is_registered(id);
}
bool SipTransport::prepare_account_line(const std::string& id, std::string* host, uint16_t* port, bool* tcp) {
  LockGuard lock(this->dialog_mutex_);
  const int i = this->registration_.find(id);
  if (i < 0 || !this->call_id_.empty() || this->terminal_transaction_pending_locked_() ||
      !this->registration_.is_registered(id))
    return false;
  const auto& a = this->registration_.account(i);
  if (a.target_ip == 0) return false;
  this->next_account_ = i;
  in_addr addr{};
  addr.s_addr = htonl(a.target_ip);
  char text[16];
  inet_ntoa_r(addr, text, sizeof(text));
  *host = text;
  *port = a.target_port;
  *tcp = a.config.tcp;
  return true;
}
void SipTransport::clear_account_line() {
  LockGuard lock(this->dialog_mutex_);
  this->next_account_ = -1;
}

bool SipTransport::registration_ingress_(const std::string& message, const sockaddr_in& src, int socket) {
  size_t declared_length = 0;
  const size_t separator = message.find("\r\n\r\n");
  if (!sip_content_length(message, &declared_length) || separator == std::string::npos ||
      declared_length != message.size() - separator - 4) return false;
  const int flow = this->registration_socket_index_(socket);
#if defined(USE_ESPHOME_VOIP_MWI) || defined(USE_ESPHOME_VOIP_BLF)
  const uint32_t ip = ntohl(src.sin_addr.s_addr); const uint16_t port = ntohs(src.sin_port);
  if (this->mwi_.handle_response(message, ip, port, socket >= 0, flow, millis()) ||
      this->mwi_.handle_notify(message, ip, port, socket >= 0, flow, millis())) return true;
#endif
  if (message.rfind("SIP/2.0 ", 0) == 0) {
    return this->registration_.handle_response(message, ntohl(src.sin_addr.s_addr), ntohs(src.sin_port),
                                               socket >= 0, flow, millis());
  }
  return false;
}

bool SipTransport::retry_authenticated_request_(const std::string& message, const std::string& method,
                                                uint16_t status) {
  if (this->active_account_ < 0 || (status != 401 && status != 407))
    return false;
  // The challenged INVITE is a completed transaction. ACK it before starting
  // a new CSeq/branch, retaining the dialog identity but not its remote tag.
  SipDigest challenge;
  uint8_t& attempts = status == 401 ? this->dialog_auth_attempts_ : this->dialog_proxy_auth_attempts_;
  if (!challenge.parse_response(message, status == 407) || ++attempts > (challenge.stale ? 3 : 2))
    return false;
  (status == 401 ? this->dialog_digest_ : this->dialog_proxy_digest_) = std::move(challenge);
  std::string body;
  SipRequestOptions options;
  if (method == "INVITE") {
    this->remote_tag_.clear();
    this->clear_invite_transaction_();
    this->branch_ = "z9hG4bK" + make_token("");
    this->invite_cseq_ = this->cseq_++;
    options.cseq_number = this->invite_cseq_;
    body = this->authenticated_invite_body_;
  } else if (method == "BYE")
    this->pending_bye_.clear();
  else if (method == "UPDATE") {
    body = message_body(this->pending_update_.request.str());
    this->pending_update_.clear();
  } else
    return false;
  if (!this->send_request_(method, body, options)) {
    SipSignal signal;
    signal.type = SipSignalType::PROTOCOL_ERROR;
    signal.status_code = 503;
    signal.call_id = this->call_id_;
    this->emit_sip_signal_(std::move(signal));
    this->reset_dialog_();
  }
  return true;
}

void SipTransport::remember_registration_routes_(const std::string& message, bool reverse) {
  this->dialog_route_count_ = 0;
  sip_record_fields(message, "Record-Route", [&](std::string_view field) {
    const std::string value = sip_record_unfold(field);
    size_t offset = 0;
    while (offset < value.size() && this->dialog_route_count_ < this->dialog_routes_.size()) {
      const size_t close = value.find('>', offset);
      const size_t comma = value.find(',', close == std::string::npos ? offset : close);
      const std::string route = trim_copy(value.substr(offset, comma == std::string::npos ? comma : comma - offset));
      if (!route.empty()) this->dialog_routes_[this->dialog_route_count_++] = route;
      if (comma == std::string::npos) break;
      offset = comma + 1;
    }
    return this->dialog_route_count_ < this->dialog_routes_.size();
  });
  if (reverse)
    std::reverse(this->dialog_routes_.begin(), this->dialog_routes_.begin() + this->dialog_route_count_);
}

}  // namespace esphome::voip_stack
#endif
