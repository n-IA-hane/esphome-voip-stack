// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#if defined(USE_ESP32) && __has_include("esphome/core/defines.h")
#include "esphome/core/defines.h"
#endif

#include "esphome/components/phone_client/net_stream.h"
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>
#ifdef USE_LDAP_DIRECTORY_BROWSE
#include <optional>
#endif

namespace esphome::ldap_directory {

inline constexpr uint32_t MAX_SEARCH_RESULTS = 256;
#ifdef USE_ESPHOME_VOIP_CONTACT_PHOTO
inline constexpr size_t CONTACT_CATEGORY_BYTES = 64;
#endif

struct Attribute {
  std::string name;
  std::vector<std::string> values;
};
struct Entry {
  std::string dn;
  std::vector<Attribute> attributes;
#ifdef USE_LDAP_DIRECTORY_BROWSE
  const Attribute *attribute(std::string_view name) const;
#endif
  std::string first(const std::string &name) const;
#ifdef USE_LDAP_DIRECTORY_QUICK_DIAL
  uint8_t quick_dial_position() const;
#endif
};
struct Search {
  std::string base_dn;
  std::string filter{"(objectClass=*)"};
  std::vector<std::string> attributes{"uid", "cn", "displayName", "telephoneNumber", "labeledURI", "ou"};
  uint32_t size_limit{64};
  uint32_t time_limit{3};
  uint8_t scope{2};
#ifdef USE_LDAP_DIRECTORY_BROWSE
  // RFC 2696. A positive page size replaces size_limit for this one request.
  uint32_t page_size{0};
  std::string page_cookie;
#endif
};
struct Result {
  uint32_t message_id{0};
  uint8_t operation{0};
  uint32_t code{0};
  Entry entry;
#ifdef USE_LDAP_DIRECTORY_BROWSE
  std::optional<std::string> page_cookie;
#endif
};

std::string escape_dn_value(const std::string &value);
bool valid_filter(const std::string &filter);
bool encode_bind(uint32_t id, const std::string &dn, const std::string &password, std::string *packet);
bool encode_search(uint32_t id, const Search &search, std::string *packet);
std::string encode_unbind(uint32_t id);
bool decode_message(std::string_view packet, Result *result, size_t max_attributes = 16, size_t max_values = 16);
// One framed LDAPMessage. Definite BER lengths only; a peer cannot grow the
// receive buffer past the caller's announced maximum.
bool read_message(phone_client::Stream &stream, std::string *packet, size_t limit, uint32_t timeout_ms);
bool read_message(phone_client::Stream &stream, char *buffer, size_t capacity, size_t *length, uint32_t timeout_ms);

class Client {
 public:
  explicit Client(phone_client::Stream &stream, size_t max_packet = 8192) : stream_(stream), max_packet_(max_packet) {}
  void set_receive_buffer(char *buffer, size_t size) { this->receive_buffer_ = buffer; this->max_packet_ = size; }
  bool bind(const std::string &dn, const std::string &password, uint32_t timeout_ms);
  bool search(const Search &search, std::vector<Entry> *entries, uint32_t timeout_ms);
  // Entries arrive one at a time; consumers may move their owned values.
  // A successful callback does not commit the directory. SUCCESS completes it;
  // sizeLimitExceeded with received rows completes a bounded partial result.
  // result_code() distinguishes those outcomes. No row reference escapes.
  bool search_each(const Search &search, const std::function<bool(Entry &&)> &consume, uint32_t timeout_ms);
  void unbind(uint32_t timeout_ms);
  uint32_t result_code() const { return this->result_code_; }
#ifdef USE_LDAP_DIRECTORY_BROWSE
  // Copy this opaque value into the next Search. Empty after the last page
  // or any failure. A paged search never accepts a partial result as success.
  const std::string &page_cookie() const { return this->page_cookie_; }
#endif

 protected:
  phone_client::Stream &stream_;
  size_t max_packet_;
  uint32_t next_id_{1}, result_code_{0};
  std::string packet_;
#ifdef USE_LDAP_DIRECTORY_BROWSE
  std::string page_cookie_;
#endif
  char *receive_buffer_{nullptr};
  bool receive_(Result *result, uint32_t timeout_ms);
};

}  // namespace esphome::ldap_directory
