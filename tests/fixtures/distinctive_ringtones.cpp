
int main(int argc, char **argv) {
  assert(argc == 2);
  Peer registrar(std::string(argv[1]) == "tcp"), direct(registrar.tcp);
  SipTransport sip;
  wire_transport = &sip;
  bind_account(sip, registrar);
  sip.local_tag_.clear();
  sip.remote_tag_.clear();
  sip.registration_.account(0).config.allow_paging_auto_answer = true;
  audio_format_list_default(&sip.offer_tx_formats_);
  audio_format_list_default(&sip.offer_rx_formats_);
  static const SipRingtone entries[] = {{"sales", "audio-file://desk"}, {"ringtone-2", "audio-file://door"}};
  sip.ringtones_ = {entries, 2};
  const std::string sales = "Alert-Info: <http://127.0.0.1>;info=SALES\r\n";
  const std::string door = "aLeRt-InFo: <http://127.0.0.1> ;\r\n INFO = ringtone-2\r\n";
  auto selected = [&](const std::string &headers) {
    return sip.ringtones_.select("INVITE sip:room@example SIP/2.0\r\n" + headers + "\r\n");
  };
  assert(selected(sales) == entries[0].url && selected(door) == entries[1].url);
  assert(!selected(sales + door) && !selected(sales + sales));
  assert(!selected("Content-Type: text/plain\r\n\r\n" + sales));
  assert(!selected("Alert-Info: <https://example.invalid/a.wav>;info=sales\r\n"));
  for (const auto &bad : {"", "autoanswer", "alert-autoanswer;delay=0", "sales;info=sales", "sales,other",
                          "sales;delay=0", "sales/../other", "unmapped", "sales%00", "sales extra"})
    assert(!selected(std::string("Alert-Info: <http://127.0.0.1>;info=") + bad + "\r\n"));

  VoipStack phone;
  phone.sink_ready = true;
  sip.accept_session = [&]() { return phone.can_accept_session_(); };
  size_t handled = 0;
  const char *fallback = "audio-file://default";
  auto ring = [&]() { return phone.get_ringtone_url(fallback); };
  auto invite = [&](Peer &peer, const std::string &id, const std::string &headers) {
    auto packet = offered_invite(peer, "office", id);
    packet.insert(packet.find("Content-Length:"), headers);
    return packet;
  };
  auto call = [&](Peer &peer, const std::string &id, const std::string &headers, const char *expected, bool automatic) {
    auto packet = invite(peer, id, headers);
    peer.send_to(sip, packet);
    expect_response(peer, 100, id);
    dispatch(sip, phone, handled);
    if (!automatic) {
      expect_response(peer, 180, id);
      assert(phone.is_ringing() && ring() == expected);
      if (id == "first") {
        peer.send_to(sip, invite(peer, "competing", door));
        expect_response(peer, 486, "competing");
        dispatch(sip, phone, handled);
        assert(ring() == expected);
      }
      if (id == "cancel") {
        auto cancel = packet.substr(0, packet.find("Content-Length:")) + "Content-Length: 0\r\n\r\n";
        cancel.replace(0, 6, "CANCEL");
        cancel.replace(cancel.find("CSeq: 1 INVITE") + 8, 6, "CANCEL");
        peer.send_to(sip, cancel);
        const auto replies = peer.drain();
        assert(replies.size() == 2 && replies[1].rfind("SIP/2.0 487 ", 0) == 0);
        dispatch(sip, phone, handled);
        assert(ring() == fallback && call_state_is_terminating(phone.call_state_));
        auto ack = cancel;
        ack.replace(0, 6, "ACK");
        ack.replace(ack.find("CSeq: 1 CANCEL") + 8, 6, "ACK");
        ack.replace(ack.find("\r\nTo: ") + 6, header_value(ack, "To").size(), header_value(replies[1], "To"));
        peer.send_to(sip, ack);
        dispatch(sip, phone, handled);
        phone.finish_call_termination_();
        assert(phone.call_state_ == CallState::IDLE && phone.incoming_ringtone_ == nullptr);
        return;
      }
      phone.answer_call();
      phone.drain();
    }
    expect_response(peer, 200, id);
    peer.send_to(sip, request(peer, "ACK", 1, "", id, sip.local_tag_, sip.remote_tag_));
    dispatch(sip, phone, handled);
    assert(phone.call_state_ == CallState::IN_CALL && ring() == fallback);
    finish_owned(sip, phone, peer, handled);
    assert(ring() == fallback && phone.incoming_ringtone_ == nullptr);
  };
  phone.auto_answer_ = false;
  call(registrar, "first", sales, entries[0].url, false);
  call(registrar, "cancel", door, entries[1].url, false);
  call(registrar, "second", "", fallback, false);
  call(registrar, "paging", "Answer-Mode: Auto\r\n" + sales, fallback, true);
  phone.auto_answer_ = true;
  call(registrar, "manual", "Answer-Mode: Manual\r\n" + sales, fallback, false);
  call(registrar, "automatic", sales, fallback, true);
  sip.accept_direct_calls_ = true;
  sip.registration_.account(0).bound = false;
  if (direct.tcp) sip.accept_tcp_client_(direct.esp, direct.address);
  call(direct, "direct", door, entries[1].url, false);
  for (auto &flow : sip.registration_flows_) sip.close_tcp_flow_(flow);
  sip.close_tcp_flow_(sip.tcp_flow_);
  sip.close_tcp_flow_(sip.inbound_tcp_flow_);
  close(sip.sip_socket_);
}
