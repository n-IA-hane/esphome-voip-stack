#include "sip_transport.h"
#include "sip_message.h"
#include "transport_host_sdk.h"
#include <cassert>
#include <chrono>
#include <deque>
#include <poll.h>
#include <thread>

using namespace esphome::voip_stack;

namespace {
struct Peer {
  int fd;
  sockaddr_in address{};
  explicit Peer(bool stream = false) {
    fd = socket(AF_INET, stream ? SOCK_STREAM : SOCK_DGRAM, 0);
    assert(fd >= 0);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0);
    socklen_t size = sizeof(address);
    assert(getsockname(fd, reinterpret_cast<sockaddr *>(&address), &size) == 0);
    if (stream) assert(listen(fd, 1) == 0);
  }
  ~Peer() { if (fd >= 0) close(fd); }
  void release() { close(fd); fd = -1; }
  uint16_t port() const { return ntohs(address.sin_port); }
  void accept_call() {
    int connection = accept(fd, nullptr, nullptr);
    assert(connection >= 0);
    close(fd);
    fd = connection;
  }
  bool ready(int timeout = 40) {
    pollfd p{fd, POLLIN, 0};
    return poll(&p, 1, timeout) == 1;
  }
  std::string pending;
  std::string read() {
    while (true) {
      auto pos = pending.find("\r\n\r\n");
      if (pos != pending.npos) {
        size_t end = pos + 4 + std::stoul(header_value(pending,"Content-Length"));
        if (pending.size() >= end) {
          std::string result = pending.substr(0, end);
          pending.erase(0, end);
          return result;
        }
      }
      assert(ready(2000));
      char bytes[8192];
      auto n = recv(fd, bytes, sizeof(bytes), 0);
      assert(n > 0);
      pending.append(bytes, n);
    }
  }
  void packet(const Peer &destination, uint8_t pt, uint8_t seq, size_t bytes = 960) {
    std::vector<uint8_t> data(12 + bytes, 0x11);
    data[0] = 0x80; data[1] = pt; data[2] = 0; data[3] = seq;
    data[11] = port() & 255;
    assert(sendto(fd, data.data(), data.size(), 0, reinterpret_cast<const sockaddr *>(&destination.address),
                  sizeof(address)) == ssize_t(data.size()));
  }
};
struct Observation {
  std::mutex lock;
  std::deque<SipSignal> signals;
  std::atomic<unsigned> frames{0};
  std::atomic<unsigned> sequence{0};
  std::condition_variable cv;
  SipSignal take(unsigned status) {
    std::unique_lock<std::mutex> guard(lock);
    assert(cv.wait_for(guard, std::chrono::seconds(2), [&] {return !signals.empty();}));
    auto signal = signals.front();
    signals.pop_front();
    assert(signal.status_code == status);
    return signal;
  }
};
template<class Ready> void wait_for(Ready ready) {
  for (int i = 0; i < 1000 && !ready(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  assert(ready());
}
}  // namespace

int main(int argc, char **argv) {
  assert(argc == 3);
  const bool tcp = std::string(argv[1]) == "tcp";
  const std::string mode(argv[2]);
  Peer sip(tcp), local, rtp, remote, second;
  local.release(); rtp.release();
  Observation observer;
  SipTransport phone(local.port(), rtp.port(), 1200, "127.0.0.1", false);
  phone.set_sip_signal_callback([](void *ctx, SipSignal signal) {
    auto &observed = *static_cast<Observation *>(ctx);
    std::lock_guard<std::mutex> guard(observed.lock);
    observed.signals.push_back(std::move(signal));
    observed.cv.notify_all();
  }, &observer);
  phone.set_audio_callback([](void *ctx, const TransportAudioFrame &frame) {
    auto &observed = *static_cast<Observation *>(ctx);
    assert((frame.bytes == 960 || (frame.bytes == 640 && unpack_audio_format(frame.format_packed).sample_rate == 16000)) &&
           frame.pcm[0] == 0x11);
    observed.sequence = frame.sequence;
    ++observed.frames;
  }, &observer);
  AudioFormatList tx, rx;
  tx.count = 3;
  rx.count = 4;
  tx.formats[0] = rx.formats[2] = {16000, PcmFormat::S16LE, 1, 20};
  tx.formats[1] = rx.formats[3] = {16000, PcmFormat::S16LE, 1, 10};
  tx.formats[2] = rx.formats[0] = {48000, PcmFormat::S16LE, 1, 10};
  rx.formats[1] = {48000, PcmFormat::S16LE, 1, 20};
  phone.set_audio_formats(tx, rx);
  assert(phone.start());
  phone.set_sip_signaling_transport(tcp);
  assert(phone.originate("127.0.0.1", sip.port()));
  assert(phone.send_invite("progress", "101", "Phone", "102", "Test"));
  if (tcp) sip.accept_call();
  const auto invite = sip.read();
  assert(invite.rfind("INVITE ", 0) == 0 && invite.find("100rel") == std::string::npos);
  const auto offered = message_body(invite);
  auto map = offered.find(" L16/48000/1");
  assert(map != offered.npos);
  auto pt = std::stoi(offered.substr(offered.rfind(':', map) + 1));
  auto answer = [&](const Peer &source) {
    auto body = offered;
    const auto at = body.find("m=audio ") + 8;
    body.replace(at, body.find(' ', at) - at, std::to_string(source.port()));
    return body;
  };
  auto reply = [&](const std::string &request, unsigned status, std::string tag, std::string body = "",
                   std::string mime = "application/sdp", std::string extra = "") {
    auto to = header_value(request, "To");
    if (to.find(";tag=") == to.npos) to += ";tag=" + tag;
    std::string message = "SIP/2.0 " + std::to_string(status) + " Reply\r\n";
    for (const char *name : {"Via","From","Call-ID","CSeq"})
      message += std::string(name) + ": " + header_value(request, name) + "\r\n";
    message += "To: " + to + "\r\nContact: <sip:102@127.0.0.1:" + std::to_string(sip.port()) + ">\r\n";
    if (!body.empty()) message += "Content-Type: " + mime + "\r\n";
    message += extra;
    message += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    auto bytes = tcp ? send(sip.fd, message.data(), message.size(), 0) :
        sendto(sip.fd, message.data(),message.size(),0,reinterpret_cast<sockaddr *>(&local.address),sizeof(local.address));
    assert(bytes == ssize_t(message.size()));
  };
  if (mode == "progress") {
    for (unsigned status : {100, 181, 182, 183, 180, 180}) {
      reply(invite, status, "A");
      if (status == 100) continue;
      auto signal = observer.take(status);
      assert(signal.type == (status == 180 ? SipSignalType::STATUS_180_RINGING : SipSignalType::STATUS_PROGRESS));
      assert(!signal.early_media && !phone.snapshot().rtp_running && !phone.snapshot().call_active);
    }
    reply(invite, 183, "A", "v=0\r\nm=audio 0 RTP/AVP 0\r\n");
    assert(!observer.take(183).early_media);
    reply(invite, 486, "A");
    assert(sip.read().rfind("ACK ", 0) == 0);
    assert(observer.take(486).type == SipSignalType::FINAL_RESPONSE);
  } else if (mode == "unusable-progress") {
    auto one_way = answer(remote);
    one_way.replace(one_way.find("a=sendrecv"), 10, "a=recvonly");
    reply(invite, 183, "A", one_way);
    assert(!observer.take(183).early_media);
    reply(invite, 183, "A", answer(remote), "text/plain");
    assert(!observer.take(183).early_media);
    reply(invite, 183, "A", answer(remote), "application/sdp", "Require: 100rel\r\n");
    assert(!observer.take(183).early_media);
    assert(!phone.snapshot().rtp_running && !phone.snapshot().call_active);
    reply(invite, 200, "B", answer(second));
    assert(sip.read().rfind("ACK ", 0) == 0);
    assert(observer.take(200).type == SipSignalType::STATUS_200_OK);
    assert(phone.prepare_media_path() && phone.commit_media_path());
    second.packet(rtp, pt, 7);
    wait_for([&]{return observer.sequence == 7;});
    assert(phone.send_bye("progress"));
    reply(sip.read(), 200, "B");
  } else {
    unsigned code = mode == "ringing-sdp" ? 180 : 183;
    auto early = answer(remote);
    if (mode == "sendonly") early.replace(early.find("a=sendrecv"), 10, "a=sendonly");
    reply(invite, code, "A", early);
    auto signal = observer.take(code);
    assert(signal.early_media && signal.selected_rx_format.sample_rate == 48000);
    assert(!phone.snapshot().call_active && phone.snapshot().pending_invite && phone.snapshot().rtp_running);
    assert(!phone.send_dtmf('1'));
    uint8_t mic[640]{};
    phone.send_audio_frame(mic, sizeof(mic));
    assert(!remote.ready());
    remote.packet(rtp, 101, 1, 4);
    remote.packet(rtp, pt, 2, 1);
    second.packet(rtp, pt, 3);
    remote.packet(rtp, pt, 4);
    wait_for([&]{return observer.sequence == 4;});
    assert(observer.frames == 1);
    if (mode == "cancel" || mode == "late-ok") {
      assert(phone.send_cancel("progress"));
      auto cancel = sip.read();
      assert(cancel.rfind("CANCEL ", 0) == 0);
      reply(cancel, 200, "A");
      reply(invite, 180, "A");
      reply(invite, 183, "B", answer(second));
      if (mode == "late-ok") {
        reply(invite, 200, "B", answer(second));
        assert(sip.read().rfind("ACK ", 0) == 0);
        auto bye = sip.read();
        assert(bye.rfind("BYE ", 0) == 0);
        reply(bye, 200, "B");
      } else {
        reply(invite, 487, "A");
        assert(sip.read().rfind("ACK ", 0) == 0);
        assert(observer.take(487).type == SipSignalType::FINAL_RESPONSE);
      }
    } else if (mode == "invalid-answer") {
      reply(invite, 200, "A", "v=0\r\nm=audio 0 RTP/AVP 0\r\n");
      assert(sip.read().rfind("ACK ", 0) == 0);
      auto bye = sip.read();
      assert(bye.rfind("BYE ", 0) == 0);
      assert(observer.take(488).type == SipSignalType::MEDIA_INCOMPATIBLE);
      reply(bye, 200, "A");
    } else if (mode == "busy") {
      reply(invite, 486, "A");
      assert(sip.read().rfind("ACK ", 0) == 0);
      assert(observer.take(486).type == SipSignalType::FINAL_RESPONSE);
    } else {
      reply(invite, code, "A", answer(remote));
      assert(!observer.take(code).early_media);
      reply(invite, 183, "B", answer(second));
      assert(!observer.take(183).early_media);
      reply(invite, 180, "B");
      assert(observer.take(180).type == SipSignalType::STATUS_180_RINGING);
      remote.packet(rtp, pt, 5);
      wait_for([&]{return observer.sequence == 5;});
      const bool fork = mode == "fork";
      auto &winner = fork ? second : remote;
      const auto tag = fork ? "B" : "A";
      auto final = answer(winner);
      const bool changed = mode == "format-change";
      if (changed) {
        const auto narrow = offered.find(" L16/16000/1");
        pt = std::stoi(offered.substr(offered.rfind(':', narrow) + 1));
        auto payload = std::to_string(pt);
        final = final.substr(0, final.find("m=audio ")) + "m=audio " + std::to_string(winner.port()) +
                " RTP/AVP " + payload + "\r\na=rtpmap:" + payload +
                " L16/16000/1\r\na=ptime:20\r\na=sendrecv\r\n";
      }
      reply(invite, 200, tag, final);
      auto ack = sip.read();
      assert(ack.rfind("ACK ", 0) == 0 && tag_from_header(header_value(ack, "To")) == tag);
      auto confirmed = observer.take(200);
      assert(confirmed.type == SipSignalType::STATUS_200_OK && confirmed.media_source_changed == (fork || changed));
      assert(phone.prepare_media_path() && phone.commit_media_path() && phone.snapshot().call_active);
      // A late 180 cannot reopen progress after answer. A repeated 2xx
      // still needs its transaction ACK, without a second media commit.
      reply(invite, 180, "A");
      reply(invite, 200, tag, final);
      assert(sip.read().rfind("ACK ", 0) == 0);
      {
        std::lock_guard<std::mutex> guard(observer.lock);
        assert(observer.signals.empty());
      }
      if (fork) remote.packet(rtp, pt, 6);
      winner.packet(rtp, pt, 7, changed ? 640 : 960);
      wait_for([&]{return observer.sequence == 7;});
      assert(observer.frames == 3);
      auto tx = confirmed.selected_tx_format;
      std::vector<uint8_t> speech(tx.nominal_frame_bytes(), 0x20);
      phone.send_audio_frame(speech.data(), speech.size());
      assert(winner.ready(1000));
      assert(phone.send_bye("progress"));
      auto bye = sip.read();
      assert(bye.rfind("BYE ", 0) == 0);
      reply(bye, 200, tag);
    }
  }
  wait_for([&]{auto s = phone.snapshot();return !s.call_active && !s.pending_invite &&
    !s.terminal_transaction_pending && !s.rtp_running && !s.media_lifecycle_phase;});
  phone.stop();
  reap_host_tasks();
  assert(video_probe::tasks == 0);
}
