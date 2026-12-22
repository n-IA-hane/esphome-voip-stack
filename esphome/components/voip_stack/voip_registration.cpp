// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#include "voip_stack.h"
#if defined(USE_ESP32) && defined(USE_ESPHOME_VOIP_REGISTRATION)
#include <algorithm>
#include <cstddef>
#include <new>
#include <esp_memory_utils.h>
#include <cstring>

#include "sip_transport.h"
#include "sip_message.h"

namespace esphome::voip_stack {
void VoipStack::dump_registration_memory_() {
  ESP_LOGI("voip_stack.registration", "capacity=%u saved_bytes=%u saved_allocated=%s saved_psram=%s",
      static_cast<unsigned>(SipRegistration::CAPACITY), static_cast<unsigned>(sizeof(SavedRegistration)),
      YESNO(this->registration_saved_ != nullptr),
      YESNO(this->registration_saved_ && esp_ptr_external_ram(this->registration_saved_.get())));
}
namespace {
template <size_t N>
void copy_setting(char (&target)[N], const std::string& value) {
  std::memset(target, 0, N);
  std::memcpy(target, value.data(), std::min(value.size(), N - 1));
}
// Use a separate key so selecting a YAML line never persists its credentials.
// The same managed slot may later be provisioned for a different SIP identity.
struct SavedPreferredLine {
  char id[33]{}, username[65]{}, domain[254]{};
  bool load(nvs_handle_t handle) {
    size_t size = sizeof(*this);
    return handle != 0 && nvs_get_blob(handle, "preferred", this, &size) == ESP_OK && size == sizeof(*this) &&
           !id[sizeof(id) - 1] && !username[sizeof(username) - 1] && !domain[sizeof(domain) - 1];
  }
  bool matches(const SipAccountConfig &config) const {
    return config.id == id && config.username == username && config.domain == domain;
  }
};
}  // namespace

void VoipStack::add_registration_account(const std::string& id, const std::string& registrar, uint16_t port,
                                         const std::string& domain, const std::string& username,
                                         const std::string& password, const std::string& auth_username,
                                         const std::string& proxy, uint16_t proxy_port, bool tcp,
                                         uint32_t expires, bool enabled) {
  if (this->registration_baseline_count_ >= SipRegistration::CAPACITY) return;
  if (!this->registration_cpp_baseline_) {
    auto owned = std::make_unique<std::vector<SipAccountConfig>>();
    owned->reserve(SipRegistration::CAPACITY);
    for (size_t i = 0; i < this->registration_baseline_count_; ++i)
      owned->push_back(this->registration_baseline_[i].materialize());
    this->registration_cpp_baseline_ = std::move(owned);
    this->registration_baseline_ = nullptr;
  }
  this->registration_cpp_baseline_->emplace_back();
  ++this->registration_baseline_count_;
  auto& c = this->registration_cpp_baseline_->back();
  c.id = id;
  c.registrar = registrar;
  c.port = port;
  c.domain = domain;
  c.username = username;
  c.password = password;
  c.auth_username = auth_username;
  c.proxy = proxy;
  c.proxy_port = proxy_port;
  c.tcp = tcp;
  c.expires = expires;
  c.enabled = enabled;
}

VoipStack::RegistrationSavedPtr VoipStack::allocate_registration_saved_(const SavedRegistration *copy_from) {
#ifdef USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
  RAMAllocator<SavedRegistration> allocator(RAMAllocator<SavedRegistration>::ALLOC_EXTERNAL);
#else
  RAMAllocator<SavedRegistration> allocator(RAMAllocator<SavedRegistration>::ALLOC_INTERNAL);
#endif
  auto *memory = allocator.allocate(1);
  if (memory == nullptr) return {};
  // Construct directly in the selected heap. A staged commit must not place
  // the capacity-dependent POD copy on the component/main-loop stack.
  return RegistrationSavedPtr(copy_from != nullptr ? new (memory) SavedRegistration(*copy_from)
                                                   : new (memory) SavedRegistration());
}

void VoipStack::initialize_registration_() {
  auto* transport = static_cast<SipTransport*>(this->transport_.get());
  transport->initialize_registration();
  transport->set_registration_keepalive_interval(this->registration_keepalive_interval_ms_);
  transport->set_registration_callback(registration_state_callback_, this, registration_dns_ready_callback_);
#ifdef USE_ESPHOME_VOIP_MWI
  transport->set_message_waiting_callback(message_waiting_callback_);
#endif
  if (!this->registration_saved_) this->registration_saved_ = this->allocate_registration_saved_();
  if (!this->registration_saved_) {
    // A persistence allocation failure must not disable ordinary volatile SIP.
    for (size_t i = 0; i < this->registration_baseline_count_; ++i) transport->set_account(this->registration_baseline_at_(i));
    return;
  }
  if (this->registration_nvs_handle_ != 0) nvs_close(this->registration_nvs_handle_);
  if (nvs_open("voip_reg", NVS_READWRITE, &this->registration_nvs_handle_) != ESP_OK)
    this->registration_nvs_handle_ = 0;
  this->load_registration_saved_();
  SavedPreferredLine preferred;
  const bool has_preference = preferred.load(this->registration_nvs_handle_);
  const auto restore = [&](const SipAccountConfig &config) {
    if (transport->set_account(config) && has_preference && preferred.matches(config))
      this->default_line_ = config.id;
  };
  for (size_t i = 0; i < this->registration_baseline_count_; ++i) {
    const auto base = this->registration_baseline_at_(i);
    bool overridden = false;
    for (const auto& item : this->registration_saved_->accounts)
      if (item.used && item.id[sizeof(item.id) - 1] == 0 && base.id == item.id) overridden = true;
    for (const auto& removed : this->registration_saved_->removed)
      if (removed.back() == 0 && base.id == removed.data()) overridden = true;
    if (!overridden) restore(base);
  }
  for (const auto& s : this->registration_saved_->accounts) {
    if (!s.used || s.removed || s.id[sizeof(s.id) - 1] || s.registrar[sizeof(s.registrar) - 1] ||
        s.domain[sizeof(s.domain) - 1] || s.username[sizeof(s.username) - 1] ||
        s.password[sizeof(s.password) - 1] || s.auth_username[sizeof(s.auth_username) - 1] ||
        s.proxy[sizeof(s.proxy) - 1])
      continue;
    SipAccountConfig c;
    c.id = s.id;
    c.registrar = s.registrar;
    c.domain = s.domain;
    c.username = s.username;
    c.password = s.password;
    c.auth_username = s.auth_username;
    c.proxy = s.proxy;
    c.port = s.port;
    c.proxy_port = s.proxy_port;
    c.tcp = s.tcp;
    c.expires = s.expires;
    c.enabled = (s.enabled & 1U) != 0;
    c.allow_paging_auto_answer = (s.enabled & 2U) != 0;
    if (c.valid()) restore(c);
  }
}

bool VoipStack::load_registration_saved_() {
  if (this->registration_nvs_handle_ == 0 || !this->registration_saved_) return false;
  size_t size = 0;
  if (nvs_get_blob(this->registration_nvs_handle_, "accounts", nullptr, &size) != ESP_OK) return false;
  const size_t header_size = offsetof(SavedRegistration, accounts);
  const size_t maximum = header_size + 4 * sizeof(SavedRegistrationAccount) + 4 * 33 + 3;
  if (size < header_size || size > maximum) return false;
#ifdef USE_ESPHOME_VOIP_STACK_SIGNALING_PSRAM
  RAMAllocator<uint8_t> allocator(RAMAllocator<uint8_t>::ALLOC_EXTERNAL);
#else
  RAMAllocator<uint8_t> allocator(RAMAllocator<uint8_t>::ALLOC_INTERNAL);
#endif
  uint8_t* blob = allocator.allocate(size);
  if (blob == nullptr) return false;
  bool valid = nvs_get_blob(this->registration_nvs_handle_, "accounts", blob, &size) == ESP_OK;
  uint32_t version = 0;
  uint16_t count = 0, removed = 0;
  if (valid) {
    std::memcpy(&version, blob, sizeof(version));
    std::memcpy(&count, blob + sizeof(version), sizeof(count));
    std::memcpy(&removed, blob + sizeof(version) + sizeof(count), sizeof(removed));
    const size_t expected = header_size + count * sizeof(SavedRegistrationAccount) + removed * 33;
    valid = version == 2 && count <= 4 && removed <= 4 && size >= expected && size - expected <= 3;
  }
  size_t used = 0;
  for (size_t i = 0; valid && i < count; ++i) {
    SavedRegistrationAccount item;
    std::memcpy(&item, blob + header_size + i * sizeof(item), sizeof(item));
    if (!item.used) continue;
    valid = item.id[sizeof(item.id) - 1] == 0 && item.registrar[sizeof(item.registrar) - 1] == 0 &&
            item.domain[sizeof(item.domain) - 1] == 0 && item.username[sizeof(item.username) - 1] == 0 &&
            item.password[sizeof(item.password) - 1] == 0 &&
            item.auth_username[sizeof(item.auth_username) - 1] == 0 &&
            item.proxy[sizeof(item.proxy) - 1] == 0;
    if (valid && used < SipRegistration::CAPACITY) this->registration_saved_->accounts[used++] = item;
  }
  size_t removed_used = 0;
  for (size_t i = 0; valid && i < removed; ++i) {
    std::array<char, 33> name;
    std::memcpy(name.data(), blob + header_size + count * sizeof(SavedRegistrationAccount) + i * 33, 33);
    valid = name.back() == 0;
    if (valid && name[0] != 0 && removed_used < SipRegistration::CAPACITY)
      this->registration_saved_->removed[removed_used++] = name;
  }
  allocator.deallocate(blob, size);
  if (!valid) {
    for (auto& account : this->registration_saved_->accounts) account = {};
    for (auto& name : this->registration_saved_->removed) name.fill(0);
  }
  return valid;
}

bool VoipStack::write_registration_saved_(const SavedRegistration& next) {
  if (this->registration_nvs_handle_ == 0 || !this->registration_saved_) return false;
  // Dedicated namespace/key avoids the global preferences queue: another
  // component's failed flush cannot make this successfully stored key appear
  // uncommitted. Account preflight still owns the transport mutex here.
  if (nvs_set_blob(this->registration_nvs_handle_, "accounts", &next, sizeof(next)) != ESP_OK) return false;
  if (nvs_commit(this->registration_nvs_handle_) == ESP_OK) return true;
  // Preserve the previous overlay when a backend reports a commit failure.
  nvs_set_blob(this->registration_nvs_handle_, "accounts", this->registration_saved_.get(),
               sizeof(*this->registration_saved_));
  nvs_commit(this->registration_nvs_handle_);
  return false;
}

bool VoipStack::save_registration_override_(const std::string& id, const SipAccountConfig* c, bool removed) {
  if (!this->registration_saved_) return false;
  auto next = this->allocate_registration_saved_(this->registration_saved_.get());
  if (!next) return false;
  for (auto& name : next->removed)
    if (name.back() == 0 && id == name.data()) name.fill(0);
  SavedRegistrationAccount* slot = nullptr;
  for (auto& item : next->accounts)
    if (item.used && id == item.id) {
      item = {};
      slot = &item;
      break;
    }
  if (removed) {
    bool baseline = false;
    for (size_t i = 0; i < this->registration_baseline_count_; ++i)
      if (this->registration_baseline_matches_(i, id)) baseline = true;
    if (baseline) {
      bool found = false;
      for (auto& name : next->removed)
        if (name[0] == 0) {
          std::memcpy(name.data(), id.c_str(), id.size() + 1);
          found = true;
          break;
        }
      if (!found) return false;
    }
  } else {
    if (c == nullptr) return false;
    if (slot == nullptr)
      for (auto& item : next->accounts)
        if (!item.used) {
          slot = &item;
          break;
        }
    if (slot == nullptr) return false;
    *slot = {};
    slot->used = 1;
    copy_setting(slot->id, id);
    copy_setting(slot->registrar, c->registrar);
    copy_setting(slot->domain, c->domain);
    copy_setting(slot->username, c->username);
    copy_setting(slot->password, c->password);
    copy_setting(slot->auth_username, c->auth_username);
    copy_setting(slot->proxy, c->proxy);
    slot->port = c->port;
    slot->proxy_port = c->proxy_port;
    slot->tcp = c->tcp;
    slot->expires = c->expires;
    // Retain the existing NVS record layout; old enabled values 0/1 stay valid.
    slot->enabled = (c->enabled ? 1U : 0U) | (c->allow_paging_auto_answer ? 2U : 0U);
  }
  if (!this->write_registration_saved_(*next)) return false;
  *this->registration_saved_ = *next;
  return true;
}

bool VoipStack::set_account(const SipAccountConfig& config, bool persist) {
  if (this->transport_ == nullptr || !config.valid()) return false;
  SipTransport::AccountCommit commit = nullptr;
  if (persist)
    commit = [](void* ctx, const std::string& id, const SipAccountConfig* c) {
      return static_cast<VoipStack*>(ctx)->save_registration_override_(id, c, false);
    };
  const bool accepted = static_cast<SipTransport*>(this->transport_.get())->set_account(config, commit, this);
#ifdef USE_VOIP_HA_AUTO_REGISTER
  // Queued changes notify from the actual apply, after successful retirement
  // and persistence. Selection must survive a failed or superseded operation.
  if (is_managed_account_id(config.id)) return accepted;
#endif
  if (accepted) {
    this->reconcile_outgoing_line_(config.id);
    this->publish_account_changed_(config.id);
  }
  return accepted;
}
bool VoipStack::remove_account(const std::string& id, bool persist) {
  if (this->transport_ == nullptr) return false;
  SipTransport::AccountCommit commit = nullptr;
  if (persist)
    commit = [](void* ctx, const std::string& id, const SipAccountConfig*) {
      return static_cast<VoipStack*>(ctx)->save_registration_override_(id, nullptr, true);
    };
  if (!static_cast<SipTransport*>(this->transport_.get())->remove_account(id, commit, this)) return false;
#ifdef USE_VOIP_HA_AUTO_REGISTER
  if (is_managed_account_id(id)) return true;
#endif
  this->reconcile_outgoing_line_(id);
  this->publish_account_changed_(id);
  return true;
}
bool VoipStack::reset_account(const std::string& id) {
  if (this->transport_ == nullptr) return false;
  auto* transport = static_cast<SipTransport*>(this->transport_.get());
  SipAccountConfig baseline;
  bool has_baseline = false;
  for (size_t i = 0; i < this->registration_baseline_count_; ++i) {
    if (this->registration_baseline_matches_(i, id)) {
      baseline = this->registration_baseline_at_(i);
      has_baseline = true;
      break;
    }
  }
  SipTransport::AccountCommit commit = [](void* ctx, const std::string& id, const SipAccountConfig*) {
    auto* self = static_cast<VoipStack*>(ctx);
    if (!self->registration_saved_) return false;
    auto next = self->allocate_registration_saved_(self->registration_saved_.get());
    if (!next) return false;
    for (auto& s : next->accounts)
      if (s.used && id == s.id) s = {};
    for (auto& name : next->removed)
      if (name.back() == 0 && id == name.data()) name.fill(0);
    if (!self->write_registration_saved_(*next)) return false;
    *self->registration_saved_ = *next;
    return true;
  };
  const bool changed = has_baseline ? transport->set_account(baseline, commit, this)
                                           : transport->remove_account(id, commit, this, true);
  if (!changed) return false;
#ifdef USE_VOIP_HA_AUTO_REGISTER
  if (is_managed_account_id(id)) return true;
#endif
  this->reconcile_outgoing_line_(id);
  this->publish_account_changed_(id);
  return true;
}
size_t VoipStack::get_account_summaries(SipAccountSummaries &out, SipAccountRegistrars *registrars) const {
  if (this->transport_ == nullptr) {
    out.fill({});
    return 0;
  }
  const auto count = static_cast<const SipTransport *>(this->transport_.get())->get_account_summaries(out, registrars);
  for (size_t i = 0; i < count; ++i) out[i].selected = this->default_line_ == out[i].account_id;
  return count;
}
bool VoipStack::get_account_snapshot(const std::string &id, SipAccountSnapshot *out) {
  return this->transport_ != nullptr &&
         static_cast<SipTransport *>(this->transport_.get())->get_account_snapshot(id, out);
}
void VoipStack::publish_account_changed_(const std::string &id) {
  if (this->account_changed_callbacks_.empty()) return;
  this->defer([this, id]() { this->account_changed_callbacks_.call(id); });
}

bool VoipStack::register_account(const std::string& id) {
  return this->transport_ != nullptr &&
         static_cast<SipTransport*>(this->transport_.get())->register_account(id, true);
}
bool VoipStack::unregister_account(const std::string& id) {
  return this->transport_ != nullptr &&
         static_cast<SipTransport*>(this->transport_.get())->register_account(id, false);
}
bool VoipStack::is_registered(const std::string& id) {
  return this->transport_ != nullptr && static_cast<SipTransport*>(this->transport_.get())->is_registered(id);
}


#ifdef USE_LDAP_DIRECTORY_MANAGED_LINES
std::string VoipStack::managed_directory_line() const {
  // A secondary line may lend credentials only to its own PBX.
  if (!is_managed_account_id(this->default_line_) || this->default_line_ == "ha") return "ha";
  if (this->transport_ == nullptr ||
      !static_cast<const SipTransport *>(this->transport_.get())->same_registrar("ha", this->default_line_))
    return {};
  return this->default_line_;
}
#endif

bool VoipStack::select_line(const std::string& id) {
  // Selecting a line changes only the next originate decision, never the
  // identity, authentication context or transport of a running call.
  if (id != "direct" && !this->is_registered(id)) return false;
  this->set_outgoing_line_(id);
  return true;
}

void VoipStack::set_outgoing_line_(const std::string &id) {
  if (this->default_line_ == id) return;
  this->default_line_ = id;
  if (this->resolve_selected_dial_target_()) this->publish_destination_();
  this->publish_account_changed_(id);
}

bool VoipStack::set_preferred_line(const std::string &id) {
  SipAccountSnapshot line;
  if (!this->get_account_snapshot(id, &line) || !line.registered || this->registration_nvs_handle_ == 0) return false;
  SavedPreferredLine prior;
  const bool stored = prior.load(this->registration_nvs_handle_);
  if (!stored || !prior.matches(line.config)) {
    SavedPreferredLine next;
    copy_setting(next.id, line.config.id);
    copy_setting(next.username, line.config.username);
    copy_setting(next.domain, line.config.domain);
    const auto handle = this->registration_nvs_handle_;
    if (nvs_set_blob(handle, "preferred", &next, sizeof(next)) != ESP_OK) return false;
    if (nvs_commit(handle) != ESP_OK) {
      if (stored) nvs_set_blob(handle, "preferred", &prior, sizeof(prior));
      else nvs_erase_key(handle, "preferred");
      nvs_commit(handle);
      return false;
    }
  }
  this->set_outgoing_line_(id);
  return true;
}

void VoipStack::reconcile_outgoing_line_(const std::string &id) {
  SavedPreferredLine preferred;
  const bool chosen = preferred.load(this->registration_nvs_handle_) && id == preferred.id;
  if (!chosen && id != this->default_line_) return;
  SipAccountSnapshot line;
  if (this->get_account_snapshot(id, &line) && (!chosen || preferred.matches(line.config))) return;
  if (chosen) {
    nvs_erase_key(this->registration_nvs_handle_, "preferred");
    nvs_commit(this->registration_nvs_handle_);
  }
  if (id != this->default_line_) return;
  // Return to the configured default, never to the next occupied pool slot.
  // The primary HA line remains the HA route while waiting for provisioning.
  this->default_line_ = this->configured_line_;
#ifdef USE_VOIP_HA_AUTO_REGISTER
  if (!is_managed_account_id(id))
#endif
    if (this->default_line_ == id) this->default_line_ = "direct";
  if (this->resolve_selected_dial_target_()) this->publish_destination_();
}
void VoipStack::start_call_on_line_(const std::string &target, const std::string &line) {
  if (!this->can_start_call_()) return;
  const std::string cleaned = sip_normalize_dial_target(target, Phonebook::MAX_ROUTE_BYTES);
  if (cleaned.empty()) return;
  if (line == "direct") {
    this->force_direct_call_ = true;
    this->call_(cleaned);
    this->force_direct_call_ = false;
    return;
  }
  if (!this->is_registered(line)) {
    this->defer([this]() { this->call_failed_trigger_.trigger("", "PBX account unavailable"); });
    return;
  }
  this->pending_line_ = line;
  this->pending_dialplan_target_ = cleaned;
  this->start_call_();
#ifdef USE_ESPHOME_VOIP_STACK_SPEAKER
  // The queued originate still owns this selector until its INVITE consumes it.
  if (this->pending_media_start_ != ApplicationMediaStart::ORIGINATE)
#endif
  if (this->transport_ != nullptr)
    static_cast<SipTransport *>(this->transport_.get())->clear_account_line();
  this->pending_line_.clear();
  this->pending_dialplan_target_.clear();
}
void VoipStack::registration_state_callback_(void* ctx, const std::string& id, RegistrationState state,
                                             uint16_t status) {
  auto* self = static_cast<VoipStack*>(ctx);
  self->defer([self, id, state, status]() {
#ifdef USE_VOIP_HA_AUTO_REGISTER
    if (state == RegistrationState::DISABLED && status == 0 && is_managed_account_id(id))
      self->reconcile_outgoing_line_(id);
#endif
    self->registration_state_trigger_.trigger(id, registration_state_name(state), status);
#ifdef USE_ESPHOME_VOIP_BLF
    self->sync_blf_contacts_();
#endif
    self->account_changed_callbacks_.call(id);
  });
}

void VoipStack::registration_dns_ready_callback_(void* ctx, SipTransport* owner) {
  auto* self = static_cast<VoipStack*>(ctx);
  // ESPHome Components have application lifetime. The transport can be
  // replaced, so retain only its identity until the main task checks it.
  self->registration_dns_owner_.store(owner, std::memory_order_release);
  self->enable_loop_soon_any_context();
}

void VoipStack::pump_registration_wake_() {
  if (this->registration_dns_owner_.load(std::memory_order_acquire) == nullptr) return;
  auto* owner = this->registration_dns_owner_.exchange(nullptr, std::memory_order_acq_rel);
  if (owner != nullptr && this->transport_.get() == owner) owner->wake_registration_from_main_loop();
}

}  // namespace esphome::voip_stack
#endif
