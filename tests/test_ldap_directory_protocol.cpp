#include "esphome/components/ldap_directory/ldap_protocol.h"
#include "esphome/components/ldap_directory/directory_contact.h"
#include <cassert>
#include <algorithm>
#include <iostream>
#include <iterator>
#include <random>

using namespace esphome::ldap_directory;
using namespace esphome::phone_client;

class Fragmented : public Stream {
 public:
  std::string input, output;
  size_t position{0};
  int read(uint8_t *data, size_t length, uint32_t) override {
    if (position == input.size()) return 0;
    const size_t count = std::min<size_t>({length, size_t(1), input.size() - position});
    std::copy_n(input.data() + position, count, data); position += count; return count;
  }
  int write(const uint8_t *data, size_t length, uint32_t) override {
    const size_t count = std::min<size_t>(length, 2); output.append(reinterpret_cast<const char *>(data), count); return count;
  }
  void close() override {}
  void interrupt() override {}
};

int main(int argc, char **argv) {
  assert(argc >= 2);
  const std::string mode = argv[1];
#ifdef USE_LDAP_DIRECTORY_BROWSE
  if (mode == "pages") {
    assert(argc == 7);
    Fragmented wire;
    wire.input.assign(std::istreambuf_iterator<char>(std::cin), {});
    Client client(wire);
    char buffer[8192];
    if (std::string(argv[2]) == "fixed") client.set_receive_buffer(buffer, sizeof(buffer));
    Search search;
    // Both an explicit size limit and zero must issue a paged wire limit of zero.
    search.size_limit = std::string(argv[2]) == "fixed" ? 1 : 0;
    search.page_size = std::stoul(argv[3]);
    const std::string scenario = argv[4];
    size_t count = 0;
    bool ok = false;
    do {
      search.page_cookie = client.page_cookie();
      if (!search.page_cookie.empty() && scenario == "invalid") search.page_cookie.append(257, 'x');
      ok = client.search_each(search, [&](Entry &&entry) {
        assert(client.page_cookie().empty() && !entry.dn.empty());
        ++count;
        return scenario != "cancel" || search.page_cookie.empty();
      }, 3000);
      if (!ok) break;
      assert(client.result_code() == 0);
    } while (!client.page_cookie().empty());
    assert(client.page_cookie().empty());
    assert(ok == (scenario == "ok"));
    assert(count == std::stoul(argv[5]));
    assert(client.result_code() == std::stoul(argv[6]));
    std::cout << wire.output;
    return 0;
  }
#endif
  if (mode == "filter") {
    assert(argc == 3);
    Search search; search.base_dn = "ou=phonebook,dc=voip"; search.filter = argv[2];
    std::string encoded;
    if (!encode_search(9, search, &encoded)) return 2;
    static const char hex[] = "0123456789abcdef";
    for (const unsigned char c : encoded) std::cout << hex[c >> 4] << hex[c & 15];
    std::cout << '\n'; return 0;
  }
  if (mode == "wire") {
    assert(argc == 6);
    TcpStream stream;
    assert(stream.connect("127.0.0.1", static_cast<uint16_t>(std::stoi(argv[2])), 3000));
    Client client(stream);
    char receive[8192]; client.set_receive_buffer(receive, sizeof(receive));
    if (!client.bind("uid=reader,ou=accounts,dc=voip", argv[5], 3000)) {
      std::cout << "BIND_ERROR " << client.result_code() << '\n'; return 0;
    }
    Search query; query.base_dn = "ou=phonebook,dc=voip"; query.filter = argv[3]; query.size_limit = std::stoi(argv[4]);
    std::vector<Entry> entries{{"previous", {}}};
    if (!client.search(query, &entries, 3000)) {
      assert(entries.size() == 1 && entries[0].dn == "previous");
      std::cout << "SEARCH_ERROR " << client.result_code() << '\n'; return 0;
    }
    std::cout << "SUCCESS " << entries.size() << '\n';
    for (const auto &entry : entries) {
      DirectoryContact contact;
      assert(map_contact(entry, "pbx.example.test", 5060, false, &contact));
      std::cout << contact.id << '|' << contact.name << '|' << contact.user << '|' << contact.host << '|' << contact.port << '|' << contact.tcp << '|' << contact.kind << '\n';
    }
    client.unbind(1000); return 0;
  }
  assert(mode == "unit");
  for (const auto &value : {"(objectClass=*)", "(&(cn=Alice*)(|(telephoneNumber=101)(telephoneNumber=102)))",
                            "(!(cn=Bob))", "(cn=Alice\\2a)", "(cn=*li*)", "(uid>=100)", "(cn~=Alice)", "(uid<=200)"})
    assert(valid_filter(value));
  for (const auto &value : {"", "cn=foo", "(cn=foo", "(cn=foo))", "(&(cn=foo))junk", "(!(cn=foo)(cn=bar))",
                            "(cn=bad\\xz)", "(cn:dn:=foo)", "()", "(&)", "(cn>=a*)"})
    assert(!valid_filter(value));
  assert(escape_dn_value(" #a,b+\"\\ ") == "\\ #a\\,b\\+\\\"\\\\\\ ");
  std::string packet;
  assert(encode_bind(1, "uid=reader,dc=voip", "fixture-password", &packet));
  Fragmented fragment; fragment.input = packet;
  std::string copy;
  assert(read_message(fragment, &copy, 8192, 1000) && copy == packet);
  Fragmented truncated; truncated.input = packet.substr(0, packet.size() - 1);
  assert(!read_message(truncated, &copy, 8192, 1000));
  Fragmented indefinite; indefinite.input = std::string("\x30\x80", 2);
  assert(!read_message(indefinite, &copy, 8192, 1000));
  Fragmented oversized; oversized.input = std::string("\x30\x84\xff\xff\xff\xff", 6);
  assert(!read_message(oversized, &copy, 8192, 1000));
  Fragmented writer;
  assert(write_all(writer, packet, 1000) && writer.output == packet);
  Result result;
  const std::string success("\x30\x0c\x02\x01\x01\x61\x07\x0a\x01\x00\x04\x00\x04\x00", 14);
  assert(decode_message(success, &result) && result.code == 0 && result.operation == 0x61);
  std::mt19937 random(17);
  for (size_t i = 0; i < 5000; ++i) {
    std::string bytes(random() % 300, '\0');
    for (auto &c : bytes) c = static_cast<char>(random());
    decode_message(bytes, &result);
  }
  Entry entry{"cn=No uid,ou=phonebook,dc=voip", {{"cn", {"Reception"}}, {"telephoneNumber", {"101"}}, {"ou", {"sip_account"}}}};
  DirectoryContact contact;
  assert(map_contact(entry, "pbx.example.test", 5070, true, &contact));
  assert(contact.id == "101" && contact.name == "Reception" && contact.user == "101" && contact.tcp && contact.port == 5070);
  entry.attributes.push_back({"labeledURI", {"sip:front%2Ddesk@192.0.2.4:5062;transport=tcp Front desk"}});
  assert(map_contact(entry, "ignored", 1, false, &contact));
  assert(contact.user == "front-desk" && contact.host == "192.0.2.4" && contact.port == 5062 && contact.tcp);
  assert(contact.uri == "sip:front%2Ddesk@192.0.2.4:5062;transport=tcp");
  assert(contact.number == "101");
  entry.attributes[1].values[0] = "+3900123456";
  assert(map_contact(entry, "ignored", 1, false, &contact));
  assert(contact.user == "front-desk" && contact.number == "+3900123456");
  entry.attributes[1].values[0] = "00101";
  assert(map_contact(entry, "ignored", 1, false, &contact));
  assert(contact.number == "00101");
  entry.attributes[1].values.clear();
  assert(map_contact(entry, "ignored", 1, false, &contact));
  assert(contact.number.empty() && contact.user == "front-desk");
  entry.attributes[1].values = {"123\nInjected"};
  assert(map_contact(entry, "ignored", 1, false, &contact) && contact.number.empty());
  entry.attributes[1].values = {std::string(1025, '1')};
  assert(map_contact(entry, "ignored", 1, false, &contact) && contact.number.empty());
  entry.attributes[1].values = {"101"};
  entry.attributes.back().values[0] = "SIP:front@192.0.2.4:5062;transport=tcp";
  assert(map_contact(entry, "ignored", 1, false, &contact) && contact.uri.rfind("sip:", 0) == 0);
  entry.attributes.back().values[0] = "sip:user:password@192.0.2.4";
  assert(!map_contact(entry, "ignored", 1, false, &contact));
  entry.attributes.back().values[0] = "sip:front@192.0.2.4;transport=tcp;transport=udp";
  assert(!map_contact(entry, "ignored", 1, false, &contact));
  entry.attributes.back().values[0] = "sip:front@[2001:db8::1]";
  assert(!map_contact(entry, "ignored", 1, false, &contact));
  for (const std::string target : {"Living%20room", "Night%20group"}) {
    entry.attributes.back().values[0] = "sip:" + target + "@192.0.2.4:5062;transport=tcp";
    assert(map_contact(entry, "ignored", 1, false, &contact));
    assert(contact.uri == entry.attributes.back().values[0]);
    assert(contact.user == (target == "Living%20room" ? "Living room" : "Night group"));
  }
  entry.attributes.back().values[0] = "sip:Living%2520room@192.0.2.4";
  assert(map_contact(entry, "ignored", 1, false, &contact));
  assert(contact.user == "Living%20room" && contact.uri == entry.attributes.back().values[0]);
  for (const std::string target : {"Living room", "bad%00user", "bad%0Auser", "bad%1Fuser", "bad%7Fuser"}) {
    entry.attributes.back().values[0] = "sip:" + target + "@192.0.2.4";
    assert(!map_contact(entry, "ignored", 1, false, &contact));
  }
  entry.attributes.pop_back();
  entry.attributes[1].values[0] = "Living room";
  assert(map_contact(entry, "pbx.example.test", 5060, false, &contact));
  assert(contact.id == "Living room" && contact.user == "Living room" && contact.kind == "sip_account");
  assert(contact.uri == "sip:Living%20room@pbx.example.test" && contact.host == "pbx.example.test" && contact.port == 5060);
  entry.attributes[2].values[0] = "contact";
  assert(!map_contact(entry, "pbx.example.test", 5060, false, &contact));
  Entry speaker{"uid=media.nest_cucina,ou=service,dc=voip",
                {{"uid", {"media.nest_cucina"}}, {"displayName", {"Nest Cucina"}}, {"ou", {"service"}},
                 {"labeledURI", {"sip:media.nest_cucina@pbx.example.test"}}}};
  assert(map_contact(speaker, "pbx.example.test", 5060, false, &contact, true));
  assert(contact.kind == "service");
  speaker.attributes.push_back({"voipService", {"media"}});
  assert(map_contact(speaker, "pbx.example.test", 5060, false, &contact));
  assert(contact.kind == "service");
  assert(map_contact(speaker, "pbx.example.test", 5060, false, &contact, true));
  assert(contact.kind == "media_player" && contact.name == "Nest Cucina");
  assert(contact.uri == "sip:media.nest_cucina@pbx.example.test");
  speaker.attributes.back().values[0] = "unknown";
  assert(map_contact(speaker, "pbx.example.test", 5060, false, &contact, true));
  assert(contact.kind == "service");
  Entry no_name{"uid=opaque,dc=voip", {{"uid", {"opaque-stable-key"}}, {"telephoneNumber", {"101"}}}};
  assert(map_contact(no_name, "pbx.example.test", 5060, false, &contact));
  assert(contact.id == "opaque-stable-key" && contact.name == "101");
  no_name.attributes.push_back({"labeledURI", {"sip:front-desk@pbx.example.test"}});
  assert(map_contact(no_name, "pbx.example.test", 5060, false, &contact));
  assert(contact.name == "front-desk");
  no_name.attributes.push_back({"displayName", {std::string(63, 'a') + "è room"}});
  assert(map_contact(no_name, "pbx.example.test", 5060, false, &contact) && contact.name == std::string(63, 'a'));
  no_name.attributes.back().values[0] += '\n';
  assert(!map_contact(no_name, "pbx.example.test", 5060, false, &contact));
  // HA publishes a photo link as an extra labeledURI value and categories as
  // businessCategory. Neither may change routing or invalidate a contact.
  const std::string photo = "http://192.0.2.10:8123/api/voip_stack/contact_photo/tok/abc.jpg";
  Entry pictured{"uid=alice,dc=voip", {{"uid", {"alice"}}, {"displayName", {"Alice Example"}}, {"ou", {"contact"}},
                                       {"labeledURI", {photo + " photo", "sip:alice@192.0.2.4"}},
                                       {"businessCategory", {"Family", "Kids"}}}};
  assert(map_contact(pictured, "pbx.example.test", 5060, false, &contact) && contact.uri == "sip:alice@192.0.2.4");
  std::string photo_url = "stale", categories = "stale";
  map_contact_media(pictured, &photo_url, &categories);
  assert(photo_url == photo && categories == "Family\nKids");
  pictured.attributes[3].values[0] = photo + "   photo";
  map_contact_media(pictured, &photo_url, nullptr);
  assert(photo_url == photo);
  pictured.attributes[3].values[0] = "HTTPS://192.0.2.10/x.jpg photo";
  map_contact_media(pictured, &photo_url, nullptr);
  assert(photo_url == "HTTPS://192.0.2.10/x.jpg");
  for (const std::string &rejected : std::vector<std::string>{photo + " Photo", photo + " photo extra", photo, "ftp://192.0.2.10/x.jpg photo",
                                     "http:// photo", "https:///bad photo", "http://192.0.2.10/\x01.jpg photo",
                                     "http://" + std::string(506, 'a') + " photo"}) {
    pictured.attributes[3].values[0] = rejected;
    map_contact_media(pictured, &photo_url, &categories);
    assert(photo_url.empty() && categories == "Family\nKids");
    assert(map_contact(pictured, "pbx.example.test", 5060, false, &contact));
  }
  pictured.attributes[3].values[0] = "http://" + std::string(505, 'a') + " photo";
  map_contact_media(pictured, &photo_url, nullptr);
  assert(photo_url.size() == CONTACT_PHOTO_URL_BYTES);
  pictured.attributes[4].name = "businesscategory";
  pictured.attributes[4].values = {"bad\nvalue", "", "Kids"};
  map_contact_media(pictured, nullptr, &categories);
  assert(categories == "Kids");
  pictured.attributes[4].values.assign(5, std::string(64, 'c'));
  map_contact_media(pictured, nullptr, &categories);
  assert(categories.size() == 3 * 64 + 2 && categories.size() <= CONTACT_CATEGORIES_BYTES);
  pictured.attributes.push_back({"TELEPHONENUMBER", {"101", "0042", "bad\nnumber",
                                  std::string(CONTACT_OTHER_NUMBERS_BYTES + 1, '1'), "+3906123456"}});
  std::string other_numbers;
  map_contact_media(pictured, nullptr, nullptr, &other_numbers);
  assert(other_numbers == "0042\n+3906123456");
  photo_url = categories = "stale";
  map_contact_media(no_name, &photo_url, &categories, &other_numbers);
  assert(photo_url.empty() && categories.empty() && other_numbers.empty());
  std::cout << "PASS bounded BER/filter/framing/atomic failure/mapping" << '\n';
}
