// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#include "directory_contact.h"
#include "../voip_stack/sip_uri_user.h"

#include <algorithm>
#include <cctype>

namespace esphome::ldap_directory {
bool map_contact(const Entry &entry, const std::string &default_host, uint16_t default_port,
                 bool default_tcp, DirectoryContact *contact, bool managed_by_ha) {
  if (contact == nullptr) return false;
  DirectoryContact result;
  result.id = entry.first("uid");
  result.name = entry.first("displayName");
  if (result.name.empty()) result.name = entry.first("cn");
  result.kind = entry.first("ou");
  std::transform(result.kind.begin(), result.kind.end(), result.kind.begin(), [](unsigned char c) { return std::tolower(c); });
  // Managed media destinations retain the standard service OU and SIP route.
  if (managed_by_ha && result.kind == "service" && entry.first("voipService") == "media")
    result.kind = "media_player";
  const bool phone = result.kind == "phone" || result.kind == "sip_account" ||
                     result.kind == "esphome" || result.kind == "browser";
  result.number = entry.first("telephoneNumber");
  // Optional display metadata must not invalidate an otherwise valid SIP URI.
  if (!result.number.empty() && !voip_stack::sip_valid_text(result.number, voip_stack::CONTACT_ID_BYTES)) result.number.clear();
  result.host = default_host; result.port = default_port; result.tcp = default_tcp;
  std::string uri;
  for (const auto &attribute : entry.attributes) {
    std::string key = attribute.name;
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return std::tolower(c); });
    if (key != "labeleduri") continue;
    for (const auto &candidate : attribute.values) {
      std::string scheme = candidate.substr(0, 5);
      std::transform(scheme.begin(), scheme.end(), scheme.begin(), [](unsigned char c) { return std::tolower(c); });
      if (scheme.rfind("sip:", 0) == 0 || scheme == "sips:") { uri = candidate; break; }
    }
    if (!uri.empty()) break;
  }
  // RFC 2079 separates an optional human label with a space. A URI itself
  // percent-encodes spaces; do not turn its label into part of a dial target.
  const size_t label = uri.find(' ');
  if (label != std::string::npos) uri.resize(label);
  if (!uri.empty()) {
    voip_stack::SipTargetParts parsed;
    if (!voip_stack::sip_parse_target_uri(uri, parsed)) return false;
    result.uri = uri;
    result.uri.replace(0, 4, "sip:");
    result.user = std::move(parsed.user);
    result.host.assign(parsed.host);
    result.port = parsed.port;
    if (parsed.has_transport) result.tcp = parsed.tcp;
  } else {
    result.user = entry.first(phone ? "uid" : "telephoneNumber");
    if (result.user.empty()) result.user = entry.first(phone ? "telephoneNumber" : "uid");
  }
  if (phone) {
    const std::string username = entry.first("uid");
    if (!voip_stack::sip_valid_username(result.user) ||
        (managed_by_ha && (!voip_stack::sip_valid_username(username) || username != result.user))) return false;
    if (result.uri.empty()) {
      if (result.user.empty() || !voip_stack::sip_valid_username(result.user) ||
          !voip_stack::sip_valid_host(result.host) || result.port == 0) return false;
      result.uri = "sip:" + voip_stack::sip_uri_user_encode(result.user) + "@" + result.host;
      if (result.port != 5060) result.uri += ":" + std::to_string(result.port);
      if (result.tcp) result.uri += ";transport=tcp";
    }
    if (result.uri.size() > voip_stack::SIP_URI_BYTES) return false;
    result.id = result.user;
    result.kind = "sip_account";
  }
  if (result.id.empty()) result.id = result.user;
  if (result.name.empty()) result.name = result.user;
  if (!voip_stack::sip_valid_text(result.name, result.name.size())) return false;
  if (result.name.size() > voip_stack::SIP_NAME_BYTES) {
    size_t end = voip_stack::SIP_NAME_BYTES;
    while (end != 0 && (static_cast<unsigned char>(result.name[end]) & 0xc0) == 0x80) --end;
    result.name.resize(end);
  }
  // An escaped SIP user may contain %20. Keep the original URI for
  // routing; a bare telephone number must still contain no spaces.
  if (result.id.empty() || !voip_stack::sip_valid_contact_identity(result.id) ||
      result.name.empty() || !voip_stack::sip_valid_text(result.name, voip_stack::SIP_NAME_BYTES) ||
      result.user.empty() || !voip_stack::sip_valid_host(result.host) || result.port == 0) return false;
  if (result.uri.empty() && (!voip_stack::sip_valid_text(result.user, voip_stack::CONTACT_ID_BYTES) ||
                             result.user.find_first_of(" @<>/\\\"|,;") != std::string::npos)) return false;
  *contact = std::move(result);
  return true;
}

#ifdef USE_ESPHOME_VOIP_CONTACT_PHOTO
namespace {
bool same_name(const std::string &name, const char *expected) {
  size_t i = 0;
  for (; i < name.size() && expected[i] != '\0'; ++i)
    if (std::tolower(static_cast<unsigned char>(name[i])) != expected[i]) return false;
  return i == name.size() && expected[i] == '\0';
}

bool photo_link(const std::string &value, std::string *url) {
  const size_t end = value.find(' ');
  if (end > CONTACT_PHOTO_URL_BYTES) return false;
  // RFC 2079 allows one or more spaces before the label.
  const size_t label = value.find_first_not_of(' ', end);
  if (label == std::string::npos || value.compare(label, std::string::npos, "photo") != 0) return false;
  std::string scheme = value.substr(0, std::min<size_t>(end, 8));
  std::transform(scheme.begin(), scheme.end(), scheme.begin(), [](unsigned char c) { return std::tolower(c); });
  const size_t host = scheme.rfind("http://", 0) == 0 ? 7 : scheme == "https://" ? 8 : 0;
  if (host == 0 || end <= host || value.find_first_of("/?#", host) == host) return false;
  for (size_t i = 0; i < end; ++i)
    if (value[i] < 0x21 || value[i] > 0x7e) return false;
  url->assign(value, 0, end);
  return true;
}
}  // namespace

void map_contact_media(const Entry &entry, std::string *photo_url, std::string *categories, std::string *other_numbers) {
  if (photo_url != nullptr) photo_url->clear();
  if (categories != nullptr) categories->clear();
  if (other_numbers != nullptr) other_numbers->clear();
  bool found = false;
  for (const auto &attribute : entry.attributes) {
    if (photo_url != nullptr && !found && same_name(attribute.name, "labeleduri")) {
      for (const auto &value : attribute.values)
        if ((found = photo_link(value, photo_url))) break;
      continue;
    }
    // The first telephoneNumber already belongs to the normal display field.
    // Keep additional caller IDs separate from the contact's dial target.
    const bool numbers = other_numbers != nullptr && same_name(attribute.name, "telephonenumber");
    if (!numbers && (categories == nullptr || !same_name(attribute.name, "businesscategory"))) continue;
    auto &list = numbers ? *other_numbers : *categories;
    const size_t limit = numbers ? CONTACT_OTHER_NUMBERS_BYTES : CONTACT_CATEGORIES_BYTES;
    for (size_t i = numbers ? 1 : 0; i < attribute.values.size(); ++i) {
      const auto &value = attribute.values[i];
      if (value.empty() || !voip_stack::sip_valid_text(value, numbers ? limit : CONTACT_CATEGORY_BYTES)) continue;
      const size_t needed = value.size() + (list.empty() ? 0 : 1);
      if (list.size() + needed > limit) continue;
      if (!list.empty()) list.push_back('\n');
      list.append(value);
    }
  }
}
#endif

}  // namespace esphome::ldap_directory
