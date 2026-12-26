// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#include "ldap_directory.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include <esp_heap_caps.h>
#include <new>

namespace esphome::ldap_directory {
static const char *const TAG = "ldap_directory";

void LdapDirectory::set_server(const std::string &host, uint16_t port, bool tls) {
  this->lock_(); this->config_.host = host; this->config_.port = port; this->config_.tls = tls; this->unlock_();
}
void LdapDirectory::set_directory(const std::string &base, const std::string &bind, const std::string &filter) {
  this->lock_(); this->config_.base_dn = base; this->config_.bind_dn = bind; this->config_.filter = filter; this->unlock_();
}
void LdapDirectory::set_credentials(const std::string &username, const std::string &password) {
  this->lock_(); this->config_.username = username; this->config_.password = password;
  this->config_.credentials_ready = !username.empty() && !password.empty(); this->unlock_();
}

void LdapDirectory::setup() {
  if (this->parent_ == nullptr) { this->mark_failed(); return; }
  this->receive_buffer_ = static_cast<char *>(allocate_(this->receive_size_, this->buffers_psram_));
  if (this->receive_buffer_ == nullptr) { this->mark_failed(); return; }
  this->stage_capacity_ = this->max_entries_;
  this->stage_ = static_cast<voip_stack::ContactEntry *>(allocate_(
      this->stage_capacity_ * sizeof(voip_stack::ContactEntry), this->buffers_psram_));
  if (this->stage_ == nullptr) {
    heap_caps_free(this->receive_buffer_); this->receive_buffer_ = nullptr;
    this->mark_failed(); return;
  }
  for (size_t i = 0; i < this->stage_capacity_; ++i) new (&this->stage_[i]) voip_stack::ContactEntry();
  if (!this->setup_worker_("ldap_directory")) {
    for (size_t i = 0; i < this->stage_capacity_; ++i) this->stage_[i].~ContactEntry();
    heap_caps_free(this->stage_); this->stage_ = nullptr; this->stage_capacity_ = 0;
    heap_caps_free(this->receive_buffer_); this->receive_buffer_ = nullptr;
    return;
  }
#ifdef USE_LDAP_DIRECTORY_API
  if (this->managed_by_ha_)
    this->register_service(&LdapDirectory::configure_directory, "configure_directory",
        {"server", "port", "base_dn", "bind_dn", "account_id", "tls", "enabled"});
  else
    this->register_service(&LdapDirectory::configure, "configure_ldap_directory",
        {"host", "port", "base_dn", "bind_dn", "filter", "tls"});
  this->register_service(&LdapDirectory::refresh, "refresh_ldap_directory");
  if (this->account_id_.empty())
    this->register_service(&LdapDirectory::configure_credentials, "configure_ldap_credentials", {"username", "password"});
#endif
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  if (!this->account_id_.empty()) {
    this->parent_->add_on_account_changed_callback([this](const std::string &id) {
#ifdef USE_LDAP_DIRECTORY_MANAGED_LINES
      // Leaving a secondary line for direct dialing also restores the HA book.
      if (this->managed_by_ha_ && (voip_stack::is_managed_account_id(id) || this->config_.line != "ha")) {
        this->account_changed_();
        return;
      }
#endif
      if (id == this->account_id_) this->account_changed_();
    });
    this->account_changed_();
  }
#endif
#ifdef USE_LDAP_DIRECTORY_BROWSE
  if (this->browse_enabled_) {
    this->browse_idle_ = this->parent_->is_idle();
    this->parent_->add_on_state_callback([this](voip_stack::CallState state) {
      const bool idle = state == voip_stack::CallState::IDLE;
      if (this->browse_idle_ == idle) return;
      this->browse_idle_ = idle;
      if (!idle && this->browsing_) this->browse_close();
      else if (this->enabled_ && this->account_loaded_) this->browse_change_.trigger();
    });
  }
#endif
  this->ready_ = true;
  this->refresh();
}

void LdapDirectory::configure_credentials(std::string username, std::string password) {
  if (!this->account_id_.empty() || username.empty() || username.size() > 1024 || password.empty() || password.size() > 256)
    return;
  this->set_credentials(username, password);
  this->interrupt_worker_();
  this->refresh();
}

void LdapDirectory::account_changed_() {
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  voip_stack::SipAccountSnapshot snapshot;
#ifdef USE_LDAP_DIRECTORY_MANAGED_LINES
  const auto line = this->managed_by_ha_ ? this->parent_->managed_directory_line() : this->account_id_;
  const bool present = !line.empty() && this->parent_->get_account_snapshot(line, &snapshot);
  const bool changed = this->config_.line != line ||
      (present && this->account_loaded_ && this->config_.username != snapshot.config.username);
  if (changed || !present) {
#ifdef USE_LDAP_DIRECTORY_BROWSE
    this->leave_page_();
#endif
    // Do not retain the old user's shortcuts while waiting for a new bind.
    this->interrupt_worker_();
    this->lock_();
    this->active_ = false;
    this->config_.line = line;
    this->config_.credentials_ready = false;
    this->config_.password.clear();
    this->unlock_();
    if (this->account_loaded_ && present) this->parent_->commit_contact_directory(this, {}, this->account_id_);
    this->account_loaded_ = false;
    this->contact_count_ = 0;
  }
#else
  const bool present = this->parent_->get_account_snapshot(this->account_id_, &snapshot);
#endif
  if (!present) {
    this->lock_(); this->config_.credentials_ready = false; this->config_.sip_aor.clear(); this->active_ = false; this->unlock_();
    this->interrupt_worker_();
    this->parent_->commit_contact_directory(this, {}, this->account_id_);
    this->account_loaded_ = false;
    this->contact_count_ = 0; this->omitted_count_ = this->discarded_count_ = 0;
    this->search_limited_ = false; this->reported_generation_ = 0;
    this->last_success_ = 0;
    this->status_ = "unconfigured";
#ifdef USE_LDAP_DIRECTORY_BROWSE
    if (this->ready_) this->browse_change_.trigger();
#endif
    return;
  }
  if (this->account_loaded_ && snapshot.revision == this->account_revision_) {
    if (snapshot.registered && this->status_ == std::string("error")) this->refresh_if_stale();
    return;
  }
  this->account_revision_ = snapshot.revision;
  this->account_loaded_ = true;
  this->lock_();
  this->config_.username = snapshot.config.username;
  this->config_.password = snapshot.config.password;
  this->config_.sip_host = snapshot.config.registrar;
  this->config_.sip_aor = snapshot.config.address_of_record();
  this->config_.sip_port = snapshot.config.port;
  this->config_.sip_tcp = snapshot.config.tcp;
  this->config_.credentials_ready = true;
  this->unlock_();
  this->interrupt_worker_();
  if (this->ready_) this->refresh();
#ifdef USE_LDAP_DIRECTORY_BROWSE
  if (this->ready_) this->browse_change_.trigger();
#endif
#endif
}

void LdapDirectory::configure(std::string host, int32_t port, std::string base, std::string bind,
                              std::string filter, bool tls) {
#ifndef USE_PHONE_CLIENT_TLS
  if (tls) { ESP_LOGW(TAG, "TLS support is not included in this firmware"); return; }
#endif
  if (host.size() > 253 || base.size() > 1024 || bind.size() > 1024 || port < 1 || port > 65535 ||
      host.find_first_of("\r\n\0", 0, 3) != std::string::npos || !valid_filter(filter)) {
    ESP_LOGW(TAG, "Rejected invalid LDAP configuration"); return;
  }
  this->set_server(host, static_cast<uint16_t>(port), tls);
  this->set_directory(base, bind, filter);
  this->interrupt_worker_();
  this->refresh();
}

void LdapDirectory::configure_directory(std::string server, int32_t port, std::string base, std::string bind,
                                       std::string account, bool tls, bool enabled) {
  if (!this->managed_by_ha_ || account != "ha" || account != this->account_id_) return;
  if (!enabled) {
#ifdef USE_LDAP_DIRECTORY_BROWSE
    this->leave_page_();
#endif
    this->lock_(); this->enabled_ = false; this->active_ = false; this->unlock_();
    this->cancel_timeout("refresh");
    this->interrupt_worker_();
    this->parent_->commit_contact_directory(this, {}, this->account_id_);
    this->contact_count_ = 0; this->omitted_count_ = this->discarded_count_ = 0;
    this->search_limited_ = false; this->reported_generation_ = 0; this->status_ = "disabled";
#ifdef USE_LDAP_DIRECTORY_BROWSE
    this->browse_change_.trigger();
#endif
    return;
  }
  if (server.empty() || server.size() > 253 || base.empty() || base.size() > 1024 || bind.size() > 1024 ||
      port < 1 || port > 65535 || server.find_first_of("\r\n\0", 0, 3) != std::string::npos) return;
#ifndef USE_PHONE_CLIENT_TLS
  if (tls) { ESP_LOGW(TAG, "TLS support is not included in this firmware"); return; }
#endif
  this->lock_();
  const bool same = this->enabled_ && this->config_.host == server && this->config_.port == port &&
      this->config_.base_dn == base && this->config_.bind_dn == bind && this->config_.tls == tls;
  this->unlock_();
  if (same) return;
  this->set_server(server, static_cast<uint16_t>(port), tls);
  this->set_directory(base, bind, "(|(telephoneNumber=*)(labeledURI=*))");
  this->lock_(); this->enabled_ = true; this->unlock_();
  this->interrupt_worker_();
  this->refresh();
#ifdef USE_LDAP_DIRECTORY_BROWSE
  this->browse_change_.trigger();
#endif
}

#ifdef USE_LDAP_DIRECTORY_BROWSE
bool LdapDirectory::browse_available() const {
  return this->browse_enabled_ && this->ready_ && this->enabled_ && this->account_loaded_ &&
      !this->config_.base_dn.empty() && !this->config_.line.empty() && this->parent_->is_idle();
}

const voip_stack::ContactEntry *LdapDirectory::quick_contact_(std::string_view id) const {
  for (size_t i = 0; i < this->parent_->get_contact_count(); ++i) {
    const auto *item = this->parent_->get_contact(i);
    if (item && item->provider == this && item->stable_id() == id &&
        std::string_view(item->account_id) == this->config_.line) return item;
  }
  return nullptr;
}

void LdapDirectory::open_quick_choices(std::string_view id, std::string_view line) {
  if (this->browsing_ || !this->browse_available() || line != this->config_.line ||
      line != this->parent_->managed_directory_line() || id.empty()) return;
  const auto *item = this->quick_contact_(id);
  if (!item || item->dial_choices.empty()) return;
  // Borrow only the committed row. The LDAP worker keeps its refresh timer
  // and stage, and any refresh invalidates this scope before replacing rows.
  this->quick_id_.assign(id);
  this->browse_scope_ = "quick:" + std::to_string(++this->browse_serial_);
  this->browsing_ = true;
  this->browse_count_ = 1;
  this->Component::set_timeout("browse", 45000, [this]() { this->browse_close(); });
  this->browse_change_.trigger();
}

void LdapDirectory::request_page_(uint32_t page) {
  if (this->quick_choices_open() || !this->browse_available() || this->browse_busy_ || page >= 65536U) return;
  this->cancel_timeout("refresh");
  this->cancel_timeout("browse");
  this->browsing_ = this->browse_busy_ = true;
  this->browse_error_ = this->browse_more_ = false;
  this->browse_count_ = 0;
  this->browse_page_ = page;
  this->browse_scope_ = "ldap:" + std::to_string(++this->browse_serial_);
  // Cancel an ordinary refresh before lending its stage to the display.
  if (!page) this->interrupt_worker_();
  this->lock_();
  this->requested_page_ = page;
  this->browse_requested_ = this->active_ = true;
  this->unlock_();
  this->wake_worker_();
  this->browse_change_.trigger();
}

void LdapDirectory::leave_page_() {
  if (!this->browsing_) return;
  this->cancel_timeout("browse");
  if (this->quick_choices_open()) {
    this->quick_id_.clear();
    this->browse_scope_.clear();
    this->browse_count_ = 0;
    this->browsing_ = false;
    this->browse_change_.trigger();
    return;
  }
  // A published page belongs to the main loop. Release its strings even
  // when a fresh quick dial book lets the worker sleep until the next timer.
  if (!this->browse_busy_) this->reset_stage_();
  this->browsing_ = this->browse_busy_ = this->browse_error_ = this->browse_more_ = false;
  this->browse_count_ = this->browse_page_ = 0;
  this->browse_scope_.clear();
  this->lock_();
  this->active_ = this->browse_requested_ = false;
  this->unlock_();
  this->interrupt_worker_();
  this->browse_change_.trigger();
}

void LdapDirectory::browse_open() { this->request_page_(0); }
void LdapDirectory::browse_previous() {
  if (this->browsing_ && this->browse_has_previous()) this->request_page_(this->browse_page_ - 1);
}
void LdapDirectory::browse_next() {
  if (this->browsing_ && this->browse_has_next()) this->request_page_(this->browse_page_ + 1);
}
void LdapDirectory::browse_close() {
  if (!this->browsing_) return;
  const bool quick = this->quick_choices_open();
  this->leave_page_();
  if (quick) return;
  // Navigation borrows the refresh timer and stage, never the committed book.
  // Resume an interrupted refresh or restore the original freshness deadline.
  const uint32_t elapsed = millis() - this->last_success_;
  const std::string_view status(this->status_);
  if ((status == "ready" || status == "truncated") && elapsed < this->refresh_ms_) {
    this->Component::set_timeout("refresh", this->refresh_ms_ - elapsed, [this]() { this->refresh(); });
  } else {
    this->refresh();
  }
}

// Store only the visible alternatives, in SIP-first order. Validated text
// cannot contain the field and record delimiters. One row can have at most
// two attributes of 16 values each, constrained further by the byte budget.
bool LdapDirectory::map_choices_(const Entry &entry, const DirectoryContact &contact, const Configuration &cfg,
                                 voip_stack::ContactText &out) {
  const auto *accounts = entry.attribute("voipSipAccount");
  const auto *numbers = entry.attribute("voipNumberLabel");
  const bool sip = contact.kind == "sip_account";
  if (accounts == nullptr && (numbers == nullptr || (!sip && numbers->values.size() < 2))) return true;
  voip_stack::ContactText packed;
  size_t count = 0;
  auto add = [&](char kind, std::string_view user, std::string_view label) {
    if (user.empty() || !voip_stack::sip_valid_text(user, 128) || !voip_stack::sip_valid_text(label, 64)) return false;
    std::string_view existing(packed);
    while (!existing.empty()) {
      if ((existing.front() == 's') == (kind == 's') && existing.substr(1, existing.find('\t') - 1) == user)
        return true;
      existing.remove_prefix(existing.find('\n') + 1);
    }
    if (++count > 32 || packed.size() + user.size() + label.size() + 3 > 1024) return false;
    packed.append(&kind, 1);
    packed.append(user.data(), user.size());
    packed.append("\t", 1);
    if (!label.empty()) packed.append(label.data(), label.size());
    packed.append("\n", 1);
    return true;
  };
  if (sip && !add('s', contact.user, contact.number)) return false;
  if (accounts != nullptr) {
    for (const auto &value : accounts->values) {
      const auto split = value.find(' ');
      const auto user = voip_stack::sip_decode_user(std::string_view(value).substr(0, split));
      if (!voip_stack::sip_valid_username(user)) return false;
      if (user == cfg.username) continue;
      const auto extension = split == std::string::npos ? std::string_view{} : std::string_view(value).substr(split + 1);
      if (!add('s', user, extension)) return false;
    }
  }
  if (numbers != nullptr) {
    // Mark only an explicitly selected, visible number. Never infer a
    // preference from LDAP value order or an account's extension.
    const auto *preferred = entry.attribute("voipPreferredNumber");
    for (const auto &value : numbers->values) {
      const auto split = value.find(' ');
      if (split == std::string::npos) return false;
      const auto number = std::string_view(value).substr(split + 1);
      const bool selected = preferred != nullptr && preferred->values.size() == 1 && preferred->values.front() == number;
      if (number.find_first_not_of("+0123456789*#") != std::string_view::npos ||
          !add(selected ? 'p' : 'n', number, std::string_view(value).substr(0, split))) return false;
    }
  } else if (!sip && !add('r', contact.user, "SIP")) {
    return false;
  }
  if (count > 1) out = std::move(packed);
  return true;
}

size_t LdapDirectory::choice_count(size_t row) const {
  const auto *contact = this->browse_contact(row);
  if (!contact) return 0;
  const std::string_view list = contact->dial_choices;
  return std::count(list.begin(), list.end(), '\n');
}

size_t LdapDirectory::preferred_choice(size_t row) const {
  const auto *contact = this->browse_contact(row);
  if (!contact) return SIZE_MAX;
  std::string_view list = contact->dial_choices;
  size_t sip = SIZE_MAX, lines = 0;
  for (size_t index = 0; !list.empty(); ++index) {
    if (list.front() == 'p') return index;
    if (list.front() == 's') { sip = index; ++lines; }
    list.remove_prefix(list.find('\n') + 1);
  }
  return lines == 1 ? sip : SIZE_MAX;
}

LdapDirectory::Choice LdapDirectory::choice(size_t row, size_t index) const {
  const auto *contact = this->browse_contact(row);
  if (!contact) return {};
  std::string_view list = contact->dial_choices;
  while (!list.empty()) {
    const auto end = list.find('\n');
    if (index-- == 0) {
      const auto split = list.find('\t');
      return {list.substr(1, split - 1), list.substr(split + 1, end - split - 1), list.front() == 's', list.front() == 'r'};
    }
    list.remove_prefix(end + 1);
  }
  return {};
}

void LdapDirectory::browse_call(std::string_view id, std::string_view scope, size_t option) {
  if (!this->browse_available() || !this->browsing_ || this->browse_busy_ || scope != this->browse_scope_) return;
  const auto line = this->parent_->managed_directory_line();
  if (line != this->config_.line || !this->parent_->is_registered(line)) return;
  const voip_stack::ContactEntry *match = nullptr;
  size_t row = SIZE_MAX;
  for (size_t i = 0; i < this->browse_count_; ++i) {
    const auto *item = this->browse_contact(i);
    if (!item || item->stable_id() != id) continue;
    if (match != nullptr) return;
    match = item;
    row = i;
  }
  if (match == nullptr || match->route.empty()) return;
  std::string target(match->route.data(), match->route.size());
  if (this->choice_count(row) > 1) {
    const auto selected = this->choice(row, option);
    if (selected.user.empty()) return;
    if (!selected.original && (selected.account || match->kind == voip_stack::ContactKind::SIP_ACCOUNT ||
                               selected.user != std::string_view(match->number))) {
      target = "sip:";
      voip_stack::sip_append_uri_user(target, selected.user);
      target += "@" + this->config_.sip_host;
      if (this->config_.sip_port != 5060) target += ":" + std::to_string(this->config_.sip_port);
      if (this->config_.sip_tcp) target += ";transport=tcp";
    }
  }
  this->browse_close();
#ifdef USE_ESPHOME_VOIP_STACK_VIDEO
  this->parent_->start_call_on_line(target, line, this->parent_->get_video_send(), this->parent_->get_video_receive());
#else
  this->parent_->start_call_on_line(target, line, false, false);
#endif
}

bool LdapDirectory::read_page_(Client &client, const Configuration &cfg, const std::string &dn, uint32_t page,
                               uint32_t generation, bool resume) {
  if (!resume) {
    this->cursor_.clear();
    this->cursor_page_ = 0;
    this->cursor_generation_ = generation;
    if (!client.bind(dn, cfg.password, this->timeout_ms_)) return false;
  }
  Search search;
  search.base_dn = cfg.base_dn;
  // Every directory row has a uid. LDAP container entries do not.
  search.filter = "(uid=*)";
  search.attributes.emplace_back("voipService");
  search.attributes.emplace_back("voipSipAccount");
  search.attributes.emplace_back("voipNumberLabel");
  search.attributes.emplace_back("voipPreferredNumber");
  search.page_size = std::min<size_t>(32, this->stage_capacity_);
  const auto deadline = phone_client::monotonic_ms() + this->timeout_ms_;
  // RFC 2696 cookies are forward-only and connection-bound. To go back,
  // replay earlier pages without keeping their rows in RAM.
  for (; this->cursor_page_ <= page; ++this->cursor_page_) {
    const auto now = phone_client::monotonic_ms();
    if (now >= deadline || this->generation_.load() != generation) return false;
    search.page_cookie = this->cursor_;
    const bool read = client.search_each(search, [&](Entry &&entry) {
      if (this->generation_.load() != generation) return false;
      if (this->cursor_page_ < page) return true;
      DirectoryContact mapped;
      if (!map_contact(entry, cfg.sip_host, cfg.sip_port, cfg.sip_tcp, &mapped, true)) return true;
      if (mapped.kind == "sip_account" && mapped.user == cfg.username) return true;
      if (this->stage_count_ >= this->stage_capacity_) return false;
      auto &contact = this->stage_[this->stage_count_++];
      if (!this->map_choices_(entry, mapped, cfg, contact.dial_choices)) return false;
      contact.id = std::move(mapped.id);
      contact.name = std::move(mapped.name);
      contact.number = std::move(mapped.number);
      contact.route = mapped.uri.empty() ? std::move(mapped.user) : std::move(mapped.uri);
      contact.account_id = cfg.line;
      contact.kind = voip_stack::contact_kind_from_string(mapped.kind);
      return true;
    }, static_cast<uint32_t>(deadline - now));
    if (!read || client.result_code() != 0) return false;
    this->cursor_ = client.page_cookie();
    if (this->cursor_.empty() && this->cursor_page_ < page) return false;
  }
  return true;
}
#endif

void LdapDirectory::refresh() {
#ifdef USE_LDAP_DIRECTORY_BROWSE
  this->leave_page_();
#endif
  if (!this->ready_ || this->is_failed() || !this->enabled_) return;
  this->cancel_timeout("refresh");
  this->lock_();
  const bool configured = this->config_.credentials_ready && !this->config_.base_dn.empty() &&
      (!this->config_.host.empty() || !this->config_.sip_host.empty());
  if (configured) this->active_ = true;
  this->unlock_();
  if (!configured) { this->status_ = "unconfigured"; return; }
  this->status_ = "updating";
  this->wake_worker_();
}

void LdapDirectory::refresh_if_stale() {
  if (this->status_ != std::string("updating") &&
      (this->last_success_ == 0 || millis() - this->last_success_ >= this->refresh_ms_)) this->refresh();
}

void LdapDirectory::worker_run_() {
  this->lock_();
  // The main loop owns a completed stage until its atomic commit finishes.
  // Keep any later refresh intent active; the consumer wakes us afterwards.
#ifdef USE_LDAP_DIRECTORY_BROWSE
  if (this->cursor_generation_ != this->generation_.load() && !this->cursor_.empty()) {
    this->cursor_.clear();
    this->unlock_();
    this->stream_.close();
    this->lock_();
  }
#endif
  if (this->pending_result_) { this->unlock_(); return; }
  if (!this->active_ || !this->enabled_ || !this->config_.credentials_ready) { this->unlock_(); return; }
  this->active_ = false;
  this->reset_stage_();
  this->result_omitted_ = 0;
  this->result_limited_ = false;
  Configuration cfg = this->config_;
  const uint32_t generation = this->generation_.load();
#ifdef USE_LDAP_DIRECTORY_BROWSE
  const bool browse = this->browse_requested_;
  const auto page = this->requested_page_;
  this->browse_requested_ = false;
  this->result_page_ = browse;
  const bool resume = browse && page == this->cursor_page_ && !this->cursor_.empty() &&
                      this->cursor_generation_ == generation;
#endif
  this->unlock_();
  voip_stack::SipTargetParts own;
  if (voip_stack::sip_parse_target_uri(cfg.sip_aor, own)) own.port = cfg.sip_port;
  const std::string host = cfg.host.empty() ? cfg.sip_host : cfg.host;
#ifdef USE_LDAP_DIRECTORY_BROWSE
  if (browse) {
    Client client(this->stream_);
    client.set_receive_buffer(this->receive_buffer_, this->receive_size_);
    std::string dn = "uid=" + escape_dn_value(cfg.username) + ",ou=accounts," + cfg.base_dn;
    if (!resume) {
      this->stream_.close();
      this->cursor_.clear();
    }
    const bool success = (resume || this->stream_.connect(host, cfg.port, this->timeout_ms_, cfg.tls, cfg.ca_pem)) &&
        generation == this->generation_.load() && this->read_page_(client, cfg, dn, page, generation, resume);
    if (!success || this->cursor_.empty() || generation != this->generation_.load()) {
      if (success) client.unbind(500);
      this->stream_.close();
      this->cursor_.clear();
    }
    this->lock_();
    if (generation == this->generation_.load()) {
      this->result_generation_ = generation;
      this->result_code_ = success ? 0 : 80;
      this->result_more_ = success && !this->cursor_.empty();
      this->pending_result_ = true;
    } else this->reset_stage_();
    this->unlock_();
    this->notify_main_();
    return;
  }
#endif
  bool ok = this->stream_.connect(host, cfg.port, this->timeout_ms_, cfg.tls, cfg.ca_pem) &&
      generation == this->generation_.load();
  uint16_t discarded = 0;
  Client client(this->stream_);
  client.set_receive_buffer(this->receive_buffer_, this->receive_size_);
  if (ok) {
    std::string dn = cfg.bind_dn.empty() ? cfg.username : cfg.bind_dn;
    const std::string token = "{username}";
    const size_t position = dn.find(token);
    if (position != std::string::npos) dn.replace(position, token.size(), escape_dn_value(cfg.username));
    ok = client.bind(dn, cfg.password, this->timeout_ms_) && generation == this->generation_.load();
    Search search;
    if (this->managed_by_ha_) search.attributes.emplace_back("voipService");
    search.base_dn = cfg.base_dn; search.filter = cfg.filter; search.size_limit = MAX_SEARCH_RESULTS;
#ifdef USE_LDAP_DIRECTORY_QUICK_DIAL
    if (this->managed_by_ha_) search.attributes.emplace_back("voipQuickDialPosition");
#endif
#ifdef USE_LDAP_DIRECTORY_BROWSE
    // Older servers interpret voipSipAccount on ou=accounts as a request
    // to collapse the normal roster. Only the ESP view keeps BLF rows intact.
    const bool quick_choices = this->browse_enabled_ && this->managed_by_ha_ &&
                               cfg.bind_dn.rfind("uid={username},ou=espbooks,", 0) == 0;
    if (quick_choices) {
      search.attributes.emplace_back("voipSipAccount");
      search.attributes.emplace_back("voipNumberLabel");
      search.attributes.emplace_back("voipPreferredNumber");
    }
#endif
#ifdef USE_ESPHOME_VOIP_CONTACT_PHOTO
    search.attributes.emplace_back("businessCategory");
#endif
    ok = ok && client.search_each(search, [&, this](Entry &&entry) {
      if (generation != this->generation_.load()) return false;
      // Subtree searches may include the organizational-unit container.
      if (entry.first("labeledURI").empty() && entry.first("telephoneNumber").empty() &&
          (entry.dn == cfg.base_dn || (entry.first("uid").empty() && entry.first("cn").empty() &&
                                       entry.first("displayName").empty()))) return true;
      DirectoryContact mapped;
      if (!map_contact(entry, cfg.sip_host, cfg.sip_port, cfg.sip_tcp, &mapped, this->managed_by_ha_)) {
        ++discarded;
        return true;
      }
      voip_stack::ContactEntry contact;
#ifdef USE_LDAP_DIRECTORY_BROWSE
      if (quick_choices && !this->map_choices_(entry, mapped, cfg, contact.dial_choices)) return false;
#endif
      contact.id = std::move(mapped.id); contact.name = std::move(mapped.name);
      contact.number = std::move(mapped.number);
      contact.route = mapped.uri.empty() ? std::move(mapped.user) : std::move(mapped.uri);
#ifdef USE_LDAP_DIRECTORY_QUICK_DIAL
      if (this->managed_by_ha_) contact.quick_dial_position = entry.quick_dial_position();
#endif
      // Do not spend a bounded stage slot on our own account. Commit also
      // verifies the current account identity when the main loop consumes it.
      if (voip_stack::sip_matches_aor(own, contact.route)) return true;
#ifdef USE_ESPHOME_VOIP_CONTACT_PHOTO
      std::string photo_url, categories, other_numbers;
      map_contact_media(entry, &photo_url, &categories, &other_numbers);
      contact.photo_url = std::move(photo_url);
      contact.categories = std::move(categories);
      contact.other_numbers = std::move(other_numbers);
#endif
      contact.ip = std::move(mapped.host); contact.port = mapped.port; contact.sip_transport_tcp = mapped.tcp;
      contact.endpoint_type = voip_stack::ContactEndpointType::SIP;
      const std::string &kind = mapped.kind;
#ifdef USE_ESPHOME_VOIP_CONTACT_METADATA
      // Only HA's managed directory defines these as non-endpoint resources.
      // An external LDAP server can use the same OU names for real SIP phones.
      contact.auto_blf = !this->managed_by_ha_ || kind == "sip_account" || kind == "esphome" || kind == "browser";
#endif
#ifdef USE_LDAP_DIRECTORY_MANAGED_LINES
      contact.account_id = cfg.line;
#else
      contact.account_id = this->account_id_;
#endif
      contact.kind = voip_stack::contact_kind_from_string(kind);
      if (contact.kind == voip_stack::ContactKind::UNKNOWN) contact.kind = voip_stack::ContactKind::CONTACT;
      this->stage_contact_(std::move(contact));
      return true;
    }, this->timeout_ms_) && generation == this->generation_.load();
    this->result_limited_ = ok && client.result_code() == 4;
  }
  if (ok) client.unbind(500);
  this->stream_.close();
  this->lock_();
  if (generation == this->generation_.load()) {
    this->result_generation_ = generation;
    this->result_discarded_ = discarded;
    if (discarded != 0 && this->stage_count_ == 0) ok = false;
    this->result_code_ = ok ? 0 : (client.result_code() == 0 ? 2 : client.result_code());
    this->pending_result_ = true;
  } else this->reset_stage_();
  this->unlock_();
  this->notify_main_();
}

void LdapDirectory::stage_contact_(voip_stack::ContactEntry &&contact) {
  // Keep a deterministic prefix without retaining the complete wire result.
  // Moving slots reuses the fixed stage; no second directory is allocated.
  const auto before = [](const voip_stack::ContactEntry &left, const voip_stack::ContactEntry &right) {
#ifdef USE_LDAP_DIRECTORY_QUICK_DIAL
    if (left.quick_dial_position != right.quick_dial_position)
      return left.quick_dial_order() < right.quick_dial_order();
#endif
    if (left.stable_id() != right.stable_id()) return left.stable_id() < right.stable_id();
    return std::string_view(left.route.data(), left.route.size()) <
           std::string_view(right.route.data(), right.route.size());
  };
  size_t position = 0;
  while (position < this->stage_count_ && !before(contact, this->stage_[position])) ++position;
  if (this->stage_count_ == this->stage_capacity_) {
    ++this->result_omitted_;
    if (position == this->stage_capacity_) return;
  } else {
    ++this->stage_count_;
  }
  for (size_t i = this->stage_count_ - 1; i > position; --i) this->stage_[i] = std::move(this->stage_[i - 1]);
  this->stage_[position] = std::move(contact);
}

void LdapDirectory::reset_stage_() {
  for (size_t i = 0; i < this->stage_count_; ++i) {
    this->stage_[i].~ContactEntry();
    new (&this->stage_[i]) voip_stack::ContactEntry();
  }
  this->stage_count_ = 0;
}

void LdapDirectory::loop() {
  this->disable_loop();
  this->lock_();
  if (!this->pending_result_) { this->unlock_(); return; }
  const auto generation = this->result_generation_, code = this->result_code_;
  const size_t count = this->stage_count_;
  const unsigned discarded = this->result_discarded_;
  const auto omitted = this->result_omitted_;
  const bool limited = this->result_limited_;
#ifdef USE_LDAP_DIRECTORY_BROWSE
  if (this->result_page_) {
    const bool current = generation == this->generation_.load() && this->browsing_;
    if (current) {
      this->browse_count_ = code == 0 ? count : 0;
      this->browse_more_ = this->result_more_;
      this->browse_busy_ = false;
      this->browse_error_ = code != 0;
    }
    if (!current || code != 0) this->reset_stage_();
    this->pending_result_ = false;
    const bool again = this->active_;
    this->unlock_();
    if (again) this->wake_worker_();
    if (current) {
      this->Component::set_timeout("browse", 45000, [this]() { this->browse_close(); });
      this->browse_change_.trigger();
    }
    return;
  }
#endif
  this->unlock_();
#ifdef USE_LDAP_DIRECTORY_BROWSE
  if (this->quick_choices_open()) this->leave_page_();
#endif
  uint32_t error = code;
  voip_stack::DirectoryCommitInfo info;
  if (generation == this->generation_.load() && error == 0) {
    // No LDAP lock across the core callback: consumers may reconfigure or
    // request another refresh. The pending flag keeps the worker off stage.
#ifdef USE_LDAP_DIRECTORY_MANAGED_LINES
    const auto committed = this->parent_->commit_contact_directory(this, this->stage_, count, this->config_.line, &info);
#else
    const auto committed = this->parent_->commit_contact_directory(this, this->stage_, count, this->account_id_, &info);
#endif
    if (committed != voip_stack::DirectoryCommitResult::APPLIED && committed != voip_stack::DirectoryCommitResult::UNCHANGED) error = 80;
  }
  this->lock_();
  this->reset_stage_();
  this->pending_result_ = false;
  const bool again = this->active_;
  this->unlock_();
  if (again) this->wake_worker_();
  if (generation != this->generation_.load()) return;
  // Install the expiry before user triggers so a reentrant reconfiguration
  // can cancel it rather than inheriting the previous generation's timer.
  this->Component::set_timeout("refresh", error == 0 ? this->refresh_ms_ : std::min<uint32_t>(this->refresh_ms_, 30000),
                               [this]() { this->refresh(); });
  if (error == 0) {
    const size_t total_omitted = omitted + info.omitted;
    const bool truncated = limited || total_omitted != 0;
    const bool changed = this->reported_generation_ != generation || this->omitted_count_ != total_omitted ||
                         this->discarded_count_ != discarded || this->search_limited_ != limited;
    this->status_ = truncated ? "truncated" : "ready";
    this->last_success_ = millis(); this->contact_count_ = info.contacts;
    this->omitted_count_ = total_omitted; this->discarded_count_ = discarded; this->search_limited_ = limited;
    this->reported_generation_ = generation;
    if (truncated || discarded != 0) this->status_set_warning(); else this->status_clear_warning();
    if (changed && truncated) {
      ESP_LOGW(TAG, "Directory capacity limited: retained=%u omitted=%u server_limited=%s; narrow the LDAP filter or reduce manual contacts",
               static_cast<unsigned>(info.contacts), static_cast<unsigned>(total_omitted), limited ? "yes" : "no");
      this->truncated_.trigger(static_cast<uint32_t>(total_omitted));
    }
    if (changed && discarded != 0) {
      ESP_LOGW(TAG, "Discarded %u invalid LDAP contact(s)", discarded);
      this->invalid_records_.trigger(discarded);
    }
    this->updated_.trigger(static_cast<uint32_t>(info.contacts));
  } else {
    this->status_ = "error"; this->status_set_warning(); this->error_.trigger(error);
    ESP_LOGW(TAG, "Directory update failed (code=%u); previous directory retained", static_cast<unsigned>(error));
  }
}

void LdapDirectory::dump_config() {
  ESP_LOGCONFIG(TAG, "LDAP directory: %s, port %u, TLS %s, capacity %u", this->status_, this->config_.port,
                this->config_.tls ? "on" : "off", this->max_entries_);
}
}  // namespace esphome::ldap_directory
