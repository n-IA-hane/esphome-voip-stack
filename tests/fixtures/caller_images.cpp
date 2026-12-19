// Two real socket endpoints. The name in From deliberately names a third host.
int main(int argc, char **argv) {
  assert(argc == 3);
  const bool tcp = std::string(argv[1]) == "tcp";
  const std::string scenario = argv[2];
  const std::string path = scenario == "pbx" ? "/portraits/rooms/Studio%20A,desk.png?size=small&v=2" :
      "/api/voip_stack/contact_photo/" + std::string(41, 'A') + "_-/" + std::string(40, 'b') + ".jpg";
  const std::string url = "https://127.0.0.1:8443" + path;
  const std::string icon = "<" + url + ">;purpose=icon";
  const std::string manual = "<sip:room@phone.invalid>;answer-after=0";
#ifdef USE_ESPHOME_VOIP_CALLER_IMAGES
  auto parse = [](const std::string &headers) {
    std::string record = "INVITE sip:line@pbx SIP/2.0\r\n" + headers + "\r\n\r\n";
    return std::string(sip_caller_image(record, "127.0.0.1"));
  };
  assert(parse("Call-Info: " + icon + ", " + manual) == url);
  assert(parse("Call-Info: " + manual + ",\r\n " + icon) == url);
  assert(parse("Call-Info: " + icon + "\r\nCall-Info: " + icon).empty());
  assert(parse("Call-Info: " + icon + ";purpose=icon").empty());
  assert(parse("Content-Type: text/plain\r\n\r\nCall-Info: " + icon).empty());
  assert(parse("Call-Info: <http://127.0.0.1:8123" + path + "> ; Purpose = Icon") == "http://127.0.0.1:8123" + path);
  for (const auto &bad : {"http://127.0.0.1@other", "http://other@127.0.0.1", "http://127.0.0.1.evil",
                          "https://127.0.0.1:0", "http://127.0.0.1:65536", "ftp://127.0.0.1", "http://127.0.0.1/.."})
    assert(parse(std::string("Call-Info: <") + bad + path + ">;purpose=icon").empty());
  const std::string ordinary = "http://127.0.0.1/photos/caller";
  for (const auto &tail : {"?q=x", "/x", "%3f", ";v=1", "/Jos%C3%A9", "/a,b"})
    assert(parse("Call-Info: <" + ordinary + tail + ">;purpose=icon") == ordinary + tail);
  for (const auto &tail : {"#x", "/../file", "/%2E%2e/file", "/%5C", "/%00", "/%0A", "%", "%2", "%zz",
                           "\\x", " x", "\tx", "\"x", "|x", "\x7f", "\x80"})
    assert(parse("Call-Info: <" + ordinary + tail + ">;purpose=icon").empty());
  const auto longest = ordinary + std::string(512 - ordinary.size(), 'a');
  assert(parse("Call-Info: <" + longest + ">;purpose=icon") == longest);
  assert(parse("Call-Info: <" + longest + "a>;purpose=icon").empty());
#endif
  Peer registrar(tcp), other(tcp);
  SipTransport sip;
  wire_transport = &sip;
  bind_account(sip, registrar);
  sip.local_tag_.clear();
  sip.remote_tag_.clear();
  sip.accept_direct_calls_ = true;
  auto &line = sip.registration_.account(0);
  line.config.allow_paging_auto_answer = true;
  if (scenario == "unbound") line.bound = false;
  if (scenario == "expired") line.binding_expires_ms = clock_ms;
  if (scenario == "proxy") line.config.proxy = "proxy.invalid";
  // An unregistered direct caller owns a new socket, never the registrar's TCP stream.
  Peer &sender = scenario == "wrong-socket" || scenario == "unbound" ? other : registrar;
  if (tcp && &sender != &registrar) sip.accept_tcp_client_(sender.esp, sender.address);
  audio_format_list_default(&sip.offer_tx_formats_);
  audio_format_list_default(&sip.offer_rx_formats_);
  VoipStack phone;
  phone.sink_ready = true;
  phone.auto_answer_ = false;
  sip.accept_session = [&]() { return phone.can_accept_session_(); };
  size_t handled = 0;
  auto invite = offered_invite(sender, scenario == "alias" ? "elsewhere" : "office", "first");
  const auto from = invite.find("From: ");
  invite.replace(from, invite.find("\r\n", from) - from, "From: <sip:remote@foreign.invalid>;tag=caller");
  const std::string headers = scenario == "automatic" ?
      "Answer-Mode: Auto\r\nCall-Info: " + manual + "\r\nCall-Info: " + icon :
      "Call-Info: " + (scenario == "bad-url" ? "<http://foreign.invalid" + path + ">;purpose=icon" : icon);
  invite.insert(invite.find("Content-Length:"), headers + "\r\n");
  sender.send_to(sip, invite);
  expect_response(sender, 100, "first");
  dispatch(sip, phone, handled);
  auto check = [&](bool present) {
#ifdef USE_ESPHOME_VOIP_CALLER_IMAGES
    assert(phone.get_incoming_photo_url() == (present ? url : ""));
    assert(phone.get_incoming_photo_host() == (present ? "127.0.0.1" : ""));
#endif
  };
  const bool shown = scenario != "unbound" && scenario != "alias" && scenario != "bad-url" &&
                     scenario != "wrong-socket" && scenario != "expired" && scenario != "proxy";
  check(shown);
  if (scenario != "automatic") {
    expect_response(sender, 180, "first");
    assert(phone.call_state_ == CallState::RINGING);
    if (scenario == "cancel") {
      auto cancel = invite.substr(0, invite.find("Content-Length:")) + "Content-Length: 0\r\n\r\n";
      cancel.replace(0, 6, "CANCEL");
      cancel.replace(cancel.find("CSeq: 1 INVITE") + 8, 6, "CANCEL");
      sender.send_to(sip, cancel);
      auto replies = sender.drain();
      assert(replies.size() == 2 && replies[1].rfind("SIP/2.0 487 ", 0) == 0);
      dispatch(sip, phone, handled);
      check(false);
      assert(call_state_is_terminating(phone.call_state_) && !phone.mic_owned);
      // The image must already be gone while the 487 is still waiting for its ACK.
      auto ack = cancel;
      ack.replace(0, 6, "ACK");
      ack.replace(ack.find("CSeq: 1 CANCEL") + 8, 6, "ACK");
      ack.replace(ack.find("\r\nTo: ") + 6, header_value(ack, "To").size(), header_value(replies[1], "To"));
      sender.send_to(sip, ack);
      dispatch(sip, phone, handled);
      phone.finish_call_termination_();
      assert(phone.call_state_ == CallState::IDLE && !phone.mic_owned);
      for (auto &flow : sip.registration_flows_) sip.close_tcp_flow_(flow);
      close(sip.sip_socket_);
      return 0;
    }
    if (scenario == "busy") {
      sender.send_to(sip, offered_invite(sender, "office", "other"));
      expect_response(sender, 486, "other");
      dispatch(sip, phone, handled);
      assert(phone.call_state_ == CallState::RINGING);
      check(true);
    }
    phone.answer_call();
    phone.drain();
  }
  expect_response(sender, 200, "first");
  sender.send_to(sip, request(sender, "ACK", 1, "", "first", sip.local_tag_, sip.remote_tag_));
  dispatch(sip, phone, handled);
  assert(phone.call_state_ == CallState::IN_CALL && phone.mic_owned);
  check(shown);
  if (scenario == "update" || scenario == "transfer") {
    SipSignal different;
    different.type = SipSignalType::CONNECTED_IDENTITY;
    different.connected_name = "Next";
    different.call_id = "previous";
    phone.on_sip_signal_received_(different);
    check(true);
    if (scenario == "update") {
      auto update = request(sender, "UPDATE", 2, "Call-Info: " + icon + "\r\n", "first", sip.local_tag_, sip.remote_tag_);
      sender.send_to(sip, update);
      expect_response(sender, 200, "first");
      dispatch(sip, phone, handled);
    } else {
      auto replacement = account_refer(sip, sender, "sip:next@pbx.example");
      check(true);
      auto ok = response(replacement, 200);
      const auto body = message_body(invite);
      ok.replace(ok.find("Content-Length: 0"), 17,
                 "Content-Type: application/sdp\r\nContent-Length: " + std::to_string(body.size()));
      sender.send_to(sip, ok + body);
      auto replies = sender.drain();
      assert(sip.call_id_ != "first" && sip.delivered.back().type == SipSignalType::CONNECTED_IDENTITY);
      assert(sip.delivered.back().media_source_changed && sip.delivered.back().call_id == "first");
      dispatch(sip, phone, handled);
      sender.send_to(sip, response(pick(replies, "BYE", "first"), 200));
      sender.send_to(sip, response(pick(replies, "NOTIFY", "first"), 200));
      sip.pump_refer_();
    }
    check(false);
  }
  auto current = sip.call_id_;
  sender.send_to(sip, request(sender, "BYE", 3, "", current, sip.local_tag_, sip.remote_tag_));
  expect_response(sender, 200, current);
  dispatch(sip, phone, handled);
  assert(phone.call_state_ == CallState::IDLE && !phone.mic_owned && sip.call_id_.empty());
  check(false);
  for (auto &flow : sip.registration_flows_) sip.close_tcp_flow_(flow);
  sip.close_tcp_flow_(sip.tcp_flow_);
  sip.close_tcp_flow_(sip.inbound_tcp_flow_);
  close(sip.sip_socket_);
}
