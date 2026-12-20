"""Read the real registration pool across wire transitions and deferred events."""
import subprocess

from test_refer_dialog_runtime import ROOT, SOURCE, block


def test_account_summaries_without_a_directory(tmp_path):
    defines = tmp_path / "esphome/core/defines.h"
    defines.parent.mkdir(parents=True)
    defines.write_text("")
    harness = (ROOT / "tests/fixtures/registration_engine.cpp").read_text().split("int main(")[0]
    adapter = (SOURCE / "voip_registration.cpp").read_text()
    transport = (SOURCE / "sip_registration_transport.cpp").read_text()
    header = (SOURCE / "voip_stack.h").read_text()
    code = harness + r'''
#include "sip_account_view.h"
#include <functional>
#include <mutex>
#include <thread>
using LockGuard = std::lock_guard<std::mutex>;
struct SipTransport {
  mutable std::mutex dialog_mutex_;
  SipRegistration &registration_;
  explicit SipTransport(SipRegistration &reg): registration_(reg) {}
  size_t get_account_summaries(SipAccountSummaries &, SipAccountRegistrars * = nullptr) const;
};
struct VoipStack {
  std::unique_ptr<SipTransport> transport_;
  std::string default_line_{"ha"};
  size_t get_account_summaries(SipAccountSummaries &, SipAccountRegistrars * = nullptr) const;
  std::vector<std::function<void()>> queue;
  void defer(std::function<void()> callback) { queue.push_back(callback); }
  void drain() { for (auto &callback : queue) callback(); queue.clear(); }
  struct {
    std::function<void(const std::string &)> call;
    bool empty() const { return !call; }
    void add(std::function<void(const std::string &)> fn) { call = fn; }
  } account_changed_callbacks_;
  struct { void trigger(const std::string &, const char *, uint16_t) {} } registration_state_trigger_;
  void publish_account_changed_(const std::string &);
  static void registration_state_callback_(void *, const std::string &, RegistrationState, uint16_t);
  ADD_CALLBACK
};
'''.replace("ADD_CALLBACK", block(header, "template<typename F> void add_on_account_changed_callback("))
    code += block(transport, "size_t SipTransport::get_account_summaries(")
    for method in ["size_t VoipStack::get_account_summaries(", "void VoipStack::publish_account_changed_(",
                   "void VoipStack::registration_state_callback_("]:
        code += "\n" + block(adapter, method)
    code += r'''
int main(int argc, char **) {
  static_assert(std::is_trivially_copyable_v<SipAccountSummary>);
  static_assert(sizeof(SipAccountSummary) <= 104);
  static VoipStack phone;
  SipAccountSummaries rows{};
  rows[0].username[0] = 'x';
  assert(phone.get_account_summaries(rows) == 0 && !rows[0].username[0]);
  Harness h(argc > 1);
  phone.transport_ = std::make_unique<SipTransport>(h.manager);
  h.hooks.notify = [](void *, const std::string &id, RegistrationState state, uint16_t code) {
    VoipStack::registration_state_callback_(&phone, id, state, code);
  };
  h.manager.set_hooks(h.hooks);
  auto main_thread = std::this_thread::get_id();
  unsigned changes = 0;
  phone.add_on_account_changed_callback([&](const std::string &id) {
    assert(std::this_thread::get_id() == main_thread && id == "ha");
    phone.get_account_summaries(rows);
    ++changes;
  });
  auto ha = h.config("ha");
  ha.username = "Kitchen phone";
  assert(h.manager.set_account(ha, 0));
  phone.publish_account_changed_("ha");
  assert(changes == 0);
  phone.drain();
  assert(changes == 1 && rows[0].username == ha.username && rows[0].selected && !rows[0].registered);
  std::thread worker([&] { LockGuard lock(phone.transport_->dialog_mutex_); h.manager.tick(0); });
  worker.join();
  assert(changes == 1);
  phone.drain();
  assert(rows[0].state == RegistrationState::REGISTERING);
  h.feed(h.first, h.success(h.first.receive(), 60), 1);
  phone.drain();
  assert(rows[0].registered && rows[0].status_code == 200);
  h.manager.tick(48001);
  h.feed(h.first, response(h.first.receive(), 503), 48002);
  phone.drain();
  assert(rows[0].registered && rows[0].state == RegistrationState::RETRY && rows[0].status_code == 503);
  const auto before_expiry = changes;
  h.manager.tick(60001);
  h.manager.tick(60002);
  phone.drain();
  assert(changes == before_expiry + 1 && !h.manager.is_registered("ha"));
  assert(!rows[0].registered && rows[0].state == RegistrationState::RETRY && rows[0].status_code == 503);

  auto manual = h.config("manual");
  manual.enabled = false;
  assert(h.manager.set_account(manual, 0));
  manual.id = "temporary";
  assert(h.manager.set_account(manual, 0));
  manual.id.assign(32, 'z');
  manual.username.clear();
  for (int i = 0; i < 32; ++i) manual.username += "é";
  assert(h.manager.set_account(manual, 0));
  SipAccountRegistrars registrars;
  assert(phone.get_account_summaries(rows, &registrars) == 4);
  assert(registrars[0] == ha.registrar && registrars[3] == manual.registrar);
  assert(rows[3].account_id == manual.id && rows[3].username == manual.username);
  assert(!rows[3].registered && !rows[3].selected && rows[3].state == RegistrationState::DISABLED);
  assert(h.manager.remove_account("temporary"));
  assert(phone.get_account_summaries(rows) == 3 && rows[2].account_id == manual.id);
  assert(!rows[3].username[0] && !rows[3].account_id[0]);
  assert(h.manager.remove_account(manual.id));
  assert(rows[2].username == manual.username);
}
'''
    cpp = tmp_path / "account_summaries.cpp"
    cpp.write_text(code)
    binary = tmp_path / "account_summaries"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
                    "-fsanitize=address,undefined", "-DUSE_ESPHOME_VOIP_REGISTRATION",
                    "-DVOIP_REGISTRATION_CAPACITY=4", "-I", str(tmp_path), "-I", str(SOURCE),
                    str(cpp), str(SOURCE / "sip_registration.cpp"), "-lcrypto", "-o", str(binary)], check=True)
    for transport_args in ([], ["tcp"]):
        subprocess.run([binary, *transport_args], check=True, timeout=5)
