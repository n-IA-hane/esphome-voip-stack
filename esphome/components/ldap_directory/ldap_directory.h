// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#include "esphome/components/phone_client/worker.h"
#include "esphome/components/voip_stack/voip_stack.h"
#include "directory_contact.h"
#include "esphome/core/automation.h"
#ifdef USE_LDAP_DIRECTORY_API
#include "esphome/components/api/custom_api_device.h"
#endif

namespace esphome::ldap_directory {

class LdapDirectory : public phone_client::WorkerComponent
#ifdef USE_LDAP_DIRECTORY_API
    , public api::CustomAPIDevice
#endif
{
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_CONNECTION; }
  void set_parent(voip_stack::VoipStack *parent) { this->parent_ = parent; }
  void set_account_id(const std::string &value) { this->account_id_ = value; }
  void set_server(const std::string &host, uint16_t port, bool tls);
  void set_directory(const std::string &base, const std::string &bind, const std::string &filter);
  void set_credentials(const std::string &username, const std::string &password);
  void set_ca_certificate(const std::string &value) { this->config_.ca_pem = value; }
  void set_timeout(uint32_t value) { this->timeout_ms_ = value; }
  void set_refresh_interval(uint32_t value) { this->refresh_ms_ = value; }
  void set_max_entries(uint8_t value) { this->max_entries_ = value; }
  void set_receive_buffer_size(size_t value) { this->receive_size_ = value; }
  void refresh();
  void refresh_if_stale();
  void configure(std::string host, int32_t port, std::string base_dn, std::string bind_dn,
                 std::string filter, bool tls);
  void configure_credentials(std::string username, std::string password);
  void configure_directory(std::string server, int32_t port, std::string base_dn, std::string bind_dn,
                           std::string account_id, bool tls, bool enabled);
  void set_managed_by_ha(bool value) { this->managed_by_ha_ = value; this->enabled_ = !value; }
  const char *status() const { return this->status_; }
  size_t contact_count() const { return this->contact_count_; }
  size_t omitted_count() const { return this->omitted_count_; }
  size_t discarded_count() const { return this->discarded_count_; }
  bool search_limited() const { return this->search_limited_; }
#ifdef USE_LDAP_DIRECTORY_BROWSE
  void set_browse_enabled(bool enabled) { this->browse_enabled_ = enabled; }
  bool browse_available() const;
  bool browsing() const { return this->browsing_; }
  bool browse_busy() const { return this->browse_busy_; }
  bool browse_error() const { return this->browse_error_; }
  size_t browse_count() const { return this->browse_count_; }
  const voip_stack::ContactEntry *browse_contact(size_t index) const {
    if (index >= this->browse_count_) return nullptr;
    return this->quick_choices_open() ? this->quick_contact_(this->quick_id_) : &this->stage_[index];
  }
  bool quick_choices_open() const { return !this->quick_id_.empty(); }
  void open_quick_choices(std::string_view id, std::string_view line);
  std::string_view browse_scope() const { return this->browse_scope_; }
  bool browse_has_previous() const { return this->browse_page_ > 0 && !this->browse_busy_; }
  bool browse_has_next() const { return this->browse_more_ && !this->browse_busy_; }
  void browse_open();
  void browse_close();
  void browse_previous();
  void browse_next();
  struct Choice {
    std::string_view user, label;
    bool account, original;
  };
  void set_navigation(std::function<bool(int)> handler) { this->parent_->set_directory_navigation(std::move(handler)); }
  size_t choice_count(size_t row) const;
  Choice choice(size_t row, size_t index) const;
  size_t preferred_choice(size_t row) const;
  void browse_call(std::string_view id, std::string_view scope, size_t option = SIZE_MAX);
  Trigger<> *get_browse_change_trigger() { return &this->browse_change_; }
#endif
  Trigger<uint32_t> *get_update_trigger() { return &this->updated_; }
  Trigger<uint32_t> *get_error_trigger() { return &this->error_; }
  Trigger<uint32_t> *get_truncated_trigger() { return &this->truncated_; }
  Trigger<uint32_t> *get_invalid_records_trigger() { return &this->invalid_records_; }
 protected:
  struct Configuration {
    std::string host, base_dn, bind_dn, filter{"(|(telephoneNumber=*)(labeledURI=*))"}, username, password, ca_pem;
#ifdef USE_LDAP_DIRECTORY_MANAGED_LINES
    std::string line;
#endif
    std::string sip_host, sip_aor;  // Bound SIP identity, never the manual LDAP bind username.
    uint16_t port{389}, sip_port{5060};
    bool tls{false}, sip_tcp{false}, credentials_ready{false};
  } config_;
#ifdef USE_LDAP_DIRECTORY_BROWSE
  // The main loop borrows the existing LDAP stage until navigation or refresh.
  // Only the worker touches the connection and the opaque paging cookie.
  bool browse_enabled_{false}, browsing_{false}, browse_busy_{false}, browse_error_{false}, browse_more_{false};
  bool browse_idle_{false};
  size_t browse_count_{0};
  uint32_t browse_page_{0}, browse_serial_{0};
  std::string browse_scope_;
  std::string quick_id_;
  const voip_stack::ContactEntry *quick_contact_(std::string_view id) const;
  bool map_choices_(const Entry &entry, const DirectoryContact &contact, const Configuration &cfg,
                    voip_stack::ContactText &out);
  Trigger<> browse_change_;
  void request_page_(uint32_t page);
  void leave_page_();
  bool browse_requested_{false}, result_page_{false}, result_more_{false};
  uint32_t requested_page_{0}, cursor_page_{0}, cursor_generation_{0};
  std::string cursor_;
  bool read_page_(Client &client, const Configuration &cfg, const std::string &dn, uint32_t page,
                  uint32_t generation, bool resume);
#endif
  void worker_run_() override;
  void account_changed_();
  void reset_stage_();
  void stage_contact_(voip_stack::ContactEntry &&contact);
  voip_stack::VoipStack *parent_{nullptr};
  std::string account_id_;
  uint32_t account_revision_{0}, timeout_ms_{5000}, refresh_ms_{300000}, last_success_{0};
  uint8_t max_entries_{64};
  char *receive_buffer_{nullptr};
  size_t receive_size_{8192};
  bool ready_{false}, active_{false}, pending_result_{false}, account_loaded_{false};
  bool managed_by_ha_{false}, enabled_{true};
  uint16_t result_discarded_{0}, result_omitted_{0};
  bool result_limited_{false}, search_limited_{false};
  size_t omitted_count_{0}, discarded_count_{0};
  uint32_t reported_generation_{0};
  uint32_t result_generation_{0}, result_code_{0};
  voip_stack::ContactEntry *stage_{nullptr};
  size_t stage_count_{0}, stage_capacity_{0};
  size_t contact_count_{0};
  const char *status_{"unconfigured"};
  Trigger<uint32_t> updated_, error_, truncated_, invalid_records_;
};

template<typename... Ts> class RefreshAction : public Action<Ts...>, public Parented<LdapDirectory> {
 public:
  void play(const Ts &...x) override { this->parent_->refresh(); }
};
}  // namespace esphome::ldap_directory
