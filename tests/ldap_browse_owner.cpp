#include "esphome/components/ldap_directory/ldap_directory.h"
#include <cassert>

class Browser : public esphome::ldap_directory::LdapDirectory {
 public:
  void tick() { worker_run_(); loop(); }
  void release() {
    using esphome::voip_stack::ContactEntry;
    stream_.close();
    for (size_t i = 0; i < stage_capacity_; ++i) stage_[i].~ContactEntry();
    free(stage_);
    free(receive_buffer_);
  }
};

int main(int argc, char **argv) {
  assert(argc == 2);
  esphome::voip_stack::VoipStack phone;
  Browser view;
  view.set_parent(&phone);
  view.set_account_id("ha");
  view.set_managed_by_ha(true);
  view.set_browse_enabled(true);
  view.set_max_entries(4);
  view.setup();
  view.configure_directory("127.0.0.1", std::stoi(argv[1]), "dc=test",
                           "uid={username},ou=espbooks,dc=test", "ha", false, true);
  assert(view.browse_available());
  phone.saved = 3;
  view.browse_open();
  assert(view.browse_busy() && !view.browse_scope().empty());
  view.tick();
  assert(view.browse_count() == 4 && view.browse_has_next() && !view.browse_has_previous());
  assert(view.browse_contact(0)->name == "Phone 000" && !view.browse_contact(4));
  const std::string scope(view.browse_scope());
  view.browse_next();
  assert(!view.browse_contact(0));
  view.tick();
  assert(view.browse_has_previous() && !view.browse_has_next());
  assert(view.browse_contact(3)->name == "Phone 007" && phone.saved == 3);
  view.browse_previous();
  view.tick();
  assert(view.browse_contact(0)->name == "Phone 000" && view.browse_scope() != scope);
  view.browse_call("row-000", scope);
  assert(phone.dialed.empty());
  phone.line = "ha2";
  phone.change(phone.line);
  assert(!view.browsing() && !view.browse_contact(0) && phone.saved == 0);
  view.browse_open();
  view.tick();
  assert(view.browse_contact(0)->name == "Phone 010");
  view.browse_call("row-010", view.browse_scope());
  assert(!view.browsing() && phone.dialed == "sip:phone-010@pbx.example.test" && phone.used == "ha2");
  view.browse_open();
  phone.idle = false;
  phone.state(esphome::voip_stack::CallState::IN_CALL);
  assert(!view.browsing() && !view.browse_available());
  view.release();
}
