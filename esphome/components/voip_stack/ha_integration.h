// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once
#ifdef USE_VOIP_HA_INTEGRATION
#include "esphome/components/api/custom_api_device.h"
#include "esphome/core/component.h"
#include "voip_stack.h"

namespace esphome::voip_stack {
#if defined(USE_ESPHOME_VOIP_REGISTRATION) && defined(USE_API_USER_DEFINED_ACTION_RESPONSES_JSON)
// CustomAPIDevice's void callbacks cannot return a result. Use ESPHome's native
// response descriptor so the provisioning client can read the occupied lines
// and actual compiled capacity on its verified connection, including after boot.
class SipLineInventory final : public api::UserServiceDynamic<> {
 public:
  explicit SipLineInventory(VoipStack *phone) : UserServiceDynamic("get_sip_accounts", {}), phone_(phone) {}

  api::ListEntitiesServicesResponse encode_list_service_response() override {
    auto info = UserServiceDynamic::encode_list_service_response();
    info.supports_response = api::enums::SUPPORTS_RESPONSE_ONLY;
    return info;
  }

 protected:
  void execute(uint32_t call_id, bool return_response) override {
    if (call_id == 0) return;
    auto *server = api::global_api_server;
    server->send_action_response_json(call_id, true, {}, [this](JsonObject root) {
      root["capacity"] = SipRegistration::CAPACITY;
      JsonArray lines = root["lines"].to<JsonArray>();
      SipAccountSummaries summaries;
      SipAccountRegistrars registrars;
      const auto count = this->phone_->get_account_summaries(summaries, &registrars);
      for (size_t i = 0; i < count; ++i) {
        const auto &line = summaries[i];
        JsonObject row = lines.add<JsonObject>();
        row["id"] = std::string_view(line.account_id);
        row["username"] = std::string_view(line.username);
        row["registrar"] = registrars[i];
        row["selected"] = line.selected;
        row["state"] = line.state == RegistrationState::UNREGISTERING ? "disconnecting" :
                       line.registered ? "connected" :
                       line.state == RegistrationState::REGISTERING ? "connecting" : "disconnected";
      }
    }, return_response);
    server->unregister_active_action_call(call_id);
  }

  VoipStack *phone_;
};
#endif

// Native API adapter only. The parent retains all call and phonebook ownership.
class VoipHAIntegration : public Component, public api::CustomAPIDevice, public Parented<VoipStack> {
 public:
  void setup() override {
    this->register_service(&VoipHAIntegration::start_call, "start_call", {"dest"});
    this->register_service(&VoipHAIntegration::start_call_on_line, "start_call_on_line", {"dest", "line", "send_video", "receive_video"});
    this->register_service(&VoipHAIntegration::hangup_call_if_id, "hangup_call_if_id", {"call_id"});
#ifdef USE_ESPHOME_VOIP_DTMF
    this->register_service(&VoipHAIntegration::send_dtmf, "send_dtmf", {"digit"});
#endif
#ifdef USE_ESPHOME_VOIP_MWI
    this->register_service(&VoipHAIntegration::call_mailbox, "call_mailbox", {"account_id", "target"});
#endif
#ifdef USE_ESPHOME_VOIP_BLF
    this->register_service(&VoipHAIntegration::pickup_contact, "pickup_contact", {"contact_id"});
#endif
    this->register_service(&VoipHAIntegration::answer_call, "answer_call");
    this->register_service(&VoipHAIntegration::decline_call, "decline_call", {"reason"});
    this->register_service(&VoipHAIntegration::hangup_call, "hangup_call");
    this->register_service(&VoipHAIntegration::set_ha_peer_name, "set_ha_peer_name", {"name"});
    this->register_service(&VoipHAIntegration::add_contact, "add_contact", {"entry"});
    this->register_service(&VoipHAIntegration::remove_contact, "remove_contact", {"entry"});
    this->register_service(&VoipHAIntegration::flush_contacts, "flush_contacts");
#ifdef USE_VOIP_HA_AUTO_REGISTER
    this->register_service(&VoipHAIntegration::register_ha_account, "register_ha_account");
    this->register_service(&VoipHAIntegration::set_ha_display_name, "set_ha_display_name", {"name"});
#endif
#ifdef USE_ESPHOME_VOIP_REGISTRATION
#ifdef USE_API_USER_DEFINED_ACTION_RESPONSES_JSON
    api::global_api_server->register_user_service(new SipLineInventory(this->parent_));
#endif
    this->register_service(&VoipHAIntegration::set_account, "set_account",
        {"account_id", "registrar", "port", "domain", "username", "password", "auth_username", "proxy", "proxy_port", "transport", "expires", "persist"});
    this->register_service(&VoipHAIntegration::remove_account, "remove_account", {"account_id", "persist"});
    this->register_service(&VoipHAIntegration::reset_account, "reset_account", {"account_id"});
    this->register_service(&VoipHAIntegration::register_account, "register_account", {"account_id"});
    this->register_service(&VoipHAIntegration::unregister_account, "unregister_account", {"account_id"});
    this->register_service(&VoipHAIntegration::select_line, "select_line", {"line"});
#endif
    // ESPHome sends retained entity states to each new API subscriber.
    this->defer([this]() { this->parent_->publish_entity_states(); });
  }
  float get_setup_priority() const override { return setup_priority::AFTER_CONNECTION; }
#ifdef USE_VOIP_HA_AUTO_REGISTER
  void register_ha_account() { this->parent_->register_account("ha"); }
  void set_ha_display_name(std::string name) { this->parent_->set_ha_display_name(name); }
#endif
#ifdef USE_ESPHOME_VOIP_REGISTRATION
  void set_account(std::string id, std::string registrar, int32_t port, std::string domain, std::string username,
      std::string password, std::string auth_username, std::string proxy, int32_t proxy_port,
      std::string transport, int32_t expires, bool persist) {
#ifdef USE_VOIP_HA_AUTO_REGISTER
    if (transport == "auto" && is_managed_account_id(id)) transport = this->parent_->configured_sip_transport_name();
#endif
    if (port < 1 || port > 65535 || proxy_port < 1 || proxy_port > 65535 || expires < 30 || expires > 86400 ||
        (transport != "udp" && transport != "tcp")) return;
    SipAccountConfig c;
    c.id = id; c.registrar = registrar; c.port = port; c.domain = domain.empty() ? registrar : domain;
    c.username = username; c.password = password; c.auth_username = auth_username; c.proxy = proxy;
    c.proxy_port = proxy_port; c.tcp = transport == "tcp"; c.expires = expires;
    this->parent_->set_account(c, persist);
  }
  void remove_account(std::string id, bool persist) { this->parent_->remove_account(id, persist); }
  void reset_account(std::string id) { this->parent_->reset_account(id); }
  void register_account(std::string id) { this->parent_->register_account(id); }
  void unregister_account(std::string id) { this->parent_->unregister_account(id); }
  void select_line(std::string id) { this->parent_->select_line(id); }
#endif
  void start_call(std::string dest) { this->parent_->call(dest); }
  void start_call_on_line(std::string dest, std::string line, bool send_video, bool receive_video) {
    this->parent_->start_call_on_line(dest, line, send_video, receive_video);
  }
  void hangup_call_if_id(std::string call_id) { this->parent_->hangup_call_if_id(call_id); }
#ifdef USE_ESPHOME_VOIP_DTMF
  void send_dtmf(std::string digit) { if (digit.size() == 1) this->parent_->send_dtmf(digit[0]); }
#endif
#ifdef USE_ESPHOME_VOIP_MWI
  void call_mailbox(std::string account_id, std::string target) { this->parent_->call_mailbox(account_id, target); }
#endif
#ifdef USE_ESPHOME_VOIP_BLF
  void pickup_contact(std::string id) { this->parent_->pickup_contact(id); }
#endif
  void answer_call() { this->parent_->answer_call(); }
  void decline_call(std::string reason) { this->parent_->decline_call(reason); }
  void hangup_call() { this->parent_->stop(); }
  void set_ha_peer_name(std::string name) { this->parent_->set_ha_peer_name(name); }
  void add_contact(std::string entry) { this->parent_->add_contact(entry); }
  void remove_contact(std::string entry) { this->parent_->remove_contact(entry); }
  void flush_contacts() { this->parent_->flush_contacts(); }
};
}  // namespace esphome::voip_stack
#endif
