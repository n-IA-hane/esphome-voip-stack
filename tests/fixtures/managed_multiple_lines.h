// One registrar, one provisioning batch, independent REGISTER transactions.
void managed_multiple_lines(Harness &h, const std::string &scenario) {
  SipTransport transport{h.manager};
  transport.registration_context_ = &transport;
  transport.registration_wake_callback_ = [](void *ctx, SipTransport *) {
    assert(std::this_thread::get_id() != main_owner);
    static_cast<SipTransport *>(ctx)->main_wake = true;
  };
  std::array<Saved, 4> saved{};
  const auto store = [](void *ctx, const std::string &id, const SipAccountConfig *config) {
    assert(std::this_thread::get_id() == main_owner);
    auto &record = *static_cast<Saved *>(ctx);
    ++record.count;
    record.removed = config == nullptr;
    if (config != nullptr) {
      assert(config->id == id);
      record.config = *config;
    }
    return true;
  };
  const auto ack = [&h](const std::string &request, int flow, uint32_t now, unsigned expiry = 3600) {
    h.feed(h.first, h.success(request, expiry), now, flow);
  };
  const std::array<std::string, 4> ids{"ha", "ha:2", "ha:3", "ha:4"};
  constexpr auto count = SipRegistration::CAPACITY;
  for (const auto *invalid : {"ha:1", "ha:0", "ha:5", "ha:22", "office:2", "HA:2"})
    assert(!transport.set_account(h.config(invalid)));
  for (size_t n = count; n-- > 0;) {
    auto config = h.config(ids[n]);
    config.username = "line" + std::to_string(n + 1);
    assert(transport.set_account(config, store, &saved[n]));
    assert(transport.register_account(ids[n], !(scenario == "multi-disabled" && n == 1)));
    assert(h.manager.find(ids[n]) < 0 && saved[n].count == 0);
  }
  // Neither a manual line nor another managed identity can take a queued slot.
  assert(!transport.set_account(h.config("manual")));
  if (count == 2) assert(!transport.set_account(h.config("ha:4")));
  transport.step(0, 1);
  for (size_t n = 0; n < count; ++n) {
    transport.step(1, 1);
    assert(saved[n].count == 1 && saved[n].config.id == ids[n] && saved[n].config.allow_paging_auto_answer);
    const int flow = h.manager.find(ids[n]);
    assert(flow >= 0);
    if (scenario == "multi-disabled" && n == 1) {
      assert(quiet(h.first) && !h.manager.is_registered(ids[n]));
      assert(h.manager.match_incoming("esphome-ha:2", INADDR_LOOPBACK, h.first.tcp, -1) == -1);
      assert(transport.register_account(ids[n], true));
      transport.step(2);
    }
    const auto request = h.first.receive();
    const auto contact = field(request, "Contact");
    const auto user = n == 0 ? "esphome-ha" : "esphome-ha%3A" + std::to_string(n + 1);
    assert(contact.find("sip:" + user + "@") != std::string::npos);
    assert(field(request, "From").find("line" + std::to_string(n + 1) + "@") != std::string::npos);
    ack(request, flow, 3);
    assert(h.manager.is_registered(ids[n]));
    assert(h.manager.match_incoming("esphome-" + ids[n], INADDR_LOOPBACK, h.first.tcp, flow) == flow);
  }
  assert(h.manager.match_incoming("ambiguous", INADDR_LOOPBACK, h.first.tcp, -1) == -1);
  if (scenario == "multi-four" || scenario == "multi-disabled") return;
  const int primary = h.manager.find("ha"), second = h.manager.find("ha:2");
  if (scenario == "multi-remove") {
    // Removing the original HA binding leaves the actual secondary identity usable.
    assert(transport.remove_account("ha", store, &saved[0]));
    transport.step(4);
    const auto retire = h.first.receive();
    assert(field(retire, "Expires") == "0" && field(retire, "Contact").find("esphome-ha@") != std::string::npos);
    ack(retire, primary, 5, 0);
    transport.step(6);
    assert(saved[0].removed && h.manager.find("ha") < 0 && h.manager.is_registered("ha:2"));
    assert(h.manager.match_incoming("esphome-ha", INADDR_LOOPBACK, h.first.tcp, -1) == -1);
    assert(!transport.set_account(h.config("manual")));
    return;
  }
  // A busy primary retains its credentials while another binding is retired.
  transport.active_line = primary;
  assert(transport.remove_account("ha", store, &saved[0]));
  assert(transport.remove_account("ha:2", store, &saved[1]));
  auto next = h.config("ha:3");
  next.username = "new-tenant";
  assert(transport.set_account(next, store, &saved[2]));
  transport.step(4);
  const auto retire = h.first.receive();
  assert(field(retire, "Expires") == "0" && field(retire, "Contact").find("esphome-ha%3A2@") != std::string::npos);
  assert(saved[2].count == 0 && saved[1].count == 1 && h.manager.is_registered("ha"));
  ack(retire, second, 5, 0);
  transport.step(6);
  const auto replacement = h.first.receive();
  assert(field(replacement, "From").find("new-tenant@") != std::string::npos);
  ack(replacement, h.manager.find("ha:3"), 7);
  assert(saved[1].removed && h.manager.find("ha:2") < 0 && h.manager.is_registered("ha:3"));
  assert(h.manager.is_registered("ha") && !saved[0].removed && quiet(h.first));
  transport.active_line = -1;
  transport.step(8);
  const auto last = h.first.receive();
  assert(field(last, "Contact").find("esphome-ha@") != std::string::npos);
  ack(last, primary, 9, 0);
  transport.step(10);
  assert(saved[0].removed && h.manager.find("ha") < 0 && h.manager.is_registered("ha:3"));
}
