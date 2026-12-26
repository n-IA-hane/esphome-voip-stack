#include "esphome/components/ldap_directory/ldap_directory.h"
#include "esphome/core/hal.h"
#include <cassert>

class Browser : public esphome::ldap_directory::LdapDirectory {
 public:
  void tick() { worker_run_(); loop(); }
  bool pending() const { return active_; }
  size_t staged() const { return stage_count_; }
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
  view.tick();
  assert(view.omitted_count() == 2 && phone.book.size() == 4);
  const auto &book = phone.book;
  assert(book.at(0)->id == "row-005" && book.at(0)->number == "+39005");
  assert(book.at(1)->id == "phone-001" && book.at(2)->id == "row-004" && book.at(3)->quick_dial_position == 64);
  assert(book.at(3)->kind == esphome::voip_stack::ContactKind::MEDIA_PLAYER);
  assert(book.at(0)->route == book.at(2)->route);
  assert(!book.find_id(book.at(0)->route, "ha"));
  assert(book.find_id("row-004", "ha") == book.at(2));
  for (size_t n = 0; n < book.size(); ++n) {
    assert(book.at(n)->account_id == "ha");
    assert(contact_can_auto_blf(*book.at(n)) == (n == 1));
  }
  // Sorted, truncated and duplicated routes still select the exact starred row.
  view.open_quick_choices("phone-001", "ha:2");
  view.open_quick_choices("row-004", "ha");
  view.open_quick_choices("row-003", "ha");
  assert(!view.browsing());
  view.open_quick_choices("phone-001", "ha");
  assert(view.quick_choices_open() && view.choice_count(0) == 3 && view.preferred_choice(0) == 0);
  assert(view.choice(0, 0).account && view.choice(0, 0).user == "phone-001");
  assert(view.choice(0, 1).user == "+39123" && view.choice(0, 2).user == "+39456");
  const std::string first_scope(view.browse_scope());
  view.browse_close();
  assert(!view.browsing() && view.refresh_delay == 300000);
  view.open_quick_choices("row-005", "ha");
  assert(view.choice_count(0) == 3 && view.preferred_choice(0) == SIZE_MAX);
  view.browse_call("row-005", first_scope, 0);
  assert(phone.dialed.empty() && view.quick_choices_open());
  view.browse_call("row-005", view.browse_scope(), 0);
  assert(!view.browsing() && phone.dialed == "sip:Daniele%20Casa@127.0.0.1" && phone.used == "ha");
  phone.dialed.clear();
  assert(phone.book.select("row-005", "ha"));
  const auto before = phone.commits;
  view.open_quick_choices("phone-001", "ha");
  const std::string refresh_scope(view.browse_scope());
  view.refresh();
  assert(!view.browsing());
  view.browse_call("phone-001", refresh_scope, 1);
  assert(phone.dialed.empty());
  view.tick();
  assert(phone.commits == before + 1 && book.at(0)->id == "phone-001");
  assert(book.current()->id == "row-005");
  view.browse_open();
  assert(view.browse_busy() && !view.browse_scope().empty());
  view.tick();
  assert(view.browse_count() == 4 && view.browse_has_next() && !view.browse_has_previous());
  assert(view.browse_contact(0)->name == "Phone 000" && !view.browse_contact(4));
  assert(view.choice_count(0) == 2 && view.preferred_choice(0) == 0);
  assert(view.choice(0, 0).user == "Studio Desk" && view.choice(0, 0).account);
  assert(view.browse_contact(3)->kind == esphome::voip_stack::ContactKind::MEDIA_PLAYER);
  assert(view.choice_count(1) == 4 && view.preferred_choice(1) == SIZE_MAX);
  assert(view.choice_count(2) == 2 && view.preferred_choice(2) == SIZE_MAX);
  const std::string scope(view.browse_scope());
  view.browse_next();
  assert(!view.browse_contact(0));
  view.tick();
  assert(view.browse_has_previous() && !view.browse_has_next());
  assert(view.choice_count(1) == 4 && view.preferred_choice(1) == SIZE_MAX);
  assert(view.browse_contact(3)->name == "Phone 007" && book.size() == 4);
  view.browse_previous();
  view.tick();
  assert(view.browse_contact(0)->name == "Phone 000" && view.browse_scope() != scope);
  view.browse_call("row-000", scope);
  assert(phone.dialed.empty());
  phone.line = "ha:2";
  phone.change(phone.line);
  assert(!view.browsing() && !view.browse_contact(0) && book.size() == 0);
  view.tick();
  assert(std::string_view(view.status()) == "error" && book.size() == 0);
  view.refresh();
  view.tick();
  assert(book.size() == 2 && book.at(0)->account_id == "ha:2");
  assert(!book.find_id("row-005", "ha") && !book.find_id("row-004", "ha:2"));
  view.open_quick_choices("phone-001", "ha:2");
  assert(view.choice_count(0) == 3 && view.preferred_choice(0) == 2);
  view.browse_call("phone-001", refresh_scope, 1);
  assert(phone.dialed.empty() && view.quick_choices_open());
  view.browse_call("phone-001", view.browse_scope(), 1);
  assert(phone.dialed == "sip:%2B39123@127.0.0.1" && phone.used == "ha:2");
  phone.dialed.clear();
  view.browse_open();
  view.tick();
  assert(view.browse_contact(0)->name == "Phone 010");
  view.browse_call("row-010", view.browse_scope());
  assert(!view.browsing() && phone.dialed == "sip:phone-010@pbx.example.test" && phone.used == "ha:2");
  assert(!view.pending() && !view.staged() && view.refresh_delay == 300000);
  for (size_t option : {0, 3}) {
    view.browse_open();
    view.tick();
    assert(view.choice_count(1) == 4 && view.choice_count(0) == 0);
    assert(view.preferred_choice(1) == 3 && view.preferred_choice(0) == SIZE_MAX);
    assert(view.choice(1, 0).user == "Daniele Casa" && view.choice(1, 0).label == "418");
    assert(view.choice(1, 1).user == "Desk" && view.choice(1, 1).label.empty());
    assert(view.choice(1, 3).label == "cell" && !view.choice(1, 3).account);
    phone.dialed.clear();
    view.browse_call("row-011", view.browse_scope());
    view.browse_call("row-011", scope, option);
    assert(phone.dialed.empty());
    view.browse_call("row-011", view.browse_scope(), option);
    assert(phone.dialed == (option == 0 ? "sip:Daniele%20Casa@127.0.0.1" : "sip:%2B39123@127.0.0.1"));
    assert(view.preferred_choice(1) == SIZE_MAX);
    assert(view.choice_count(1) == 0 && !view.browsing() && phone.used == "ha:2");
  }
  now_ms += 300;
  view.browse_open();
  view.tick();
  assert(view.browse_timer && !view.refresh_delay);
  auto timeout = view.browse_timer;
  now_ms += 45000;
  timeout();
  assert(!view.pending() && view.refresh_delay == 254700);
  view.browse_open();
  view.browse_close();
  assert(!view.pending() && view.refresh_delay == 254700);
  view.browse_open();
  phone.idle = false;
  phone.state(esphome::voip_stack::CallState::CALLING);
  const auto changes = view.get_browse_change_trigger()->count;
  phone.state(esphome::voip_stack::CallState::IN_CALL);
  assert(view.get_browse_change_trigger()->count == changes);
  assert(!view.browsing() && !view.browse_available() && !view.pending());
  phone.idle = true;
  phone.state(esphome::voip_stack::CallState::IDLE);
  assert(view.get_browse_change_trigger()->count == changes + 1);
  view.browse_open();
  now_ms += 300000;
  view.browse_close();
  assert(view.pending());
  phone.line = "direct";
  phone.change(phone.line);
  assert(book.size() == 0);
  view.tick();
  assert(book.size() == 2 && book.at(0)->id == "row-000" && book.at(0)->account_id == "ha");
  view.refresh();
  view.browse_open();
  view.browse_close();
  assert(view.pending());
  view.configure_directory("127.0.0.1", std::stoi(argv[1]), "dc=test",
                           "uid={username},ou=accounts,dc=test", "ha", false, true);
  view.tick();
  view.open_quick_choices("phone-001", "ha");
  assert(!view.browsing() && book.size() == 2);
  view.release();
}
