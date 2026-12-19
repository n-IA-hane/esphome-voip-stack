// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#include "sip_record.h"
#include "sip_registration.h"
#include "sip_types.h"

#if defined(USE_ESPHOME_VOIP_CALLER_IMAGES) && defined(USE_ESPHOME_VOIP_REGISTRATION)
namespace esphome::voip_stack {

// The PBX serves one opaque capability per JPEG. Its HTTP(S) port is independent
// of the SIP listener. The display checks its configured origin before fetching.
inline bool sip_caller_image_url(std::string_view url, std::string_view registrar) {
  constexpr std::string_view prefix = "/api/voip_stack/contact_photo/";
  const size_t scheme = url.substr(0, 7) == "http://" ? 7 : url.substr(0, 8) == "https://" ? 8 : 0;
  if (scheme == 0 || url.size() > 512 || !sip_valid_host(registrar)) return false;
  url.remove_prefix(scheme);
  const auto slash = url.find('/');
  if (slash == url.npos) return false;
  const auto authority = url.substr(0, slash);
  const auto colon = authority.find(':');
  if (authority.substr(0, colon) != registrar) return false;
  if (colon != authority.npos) {
    const auto text = authority.substr(colon + 1);
    if (text.empty() || text.size() > 5) return false;
    unsigned port = 0;
    for (char c : text) {
      if (c < '0' || c > '9') return false;
      port = port * 10U + unsigned(c - '0');
    }
    if (port == 0 || port > 65535) return false;
  }
  url.remove_prefix(slash);
  if (url.substr(0, prefix.size()) != prefix) return false;
  url.remove_prefix(prefix.size());
  // HA photo_token is unpadded base64url and the picture ID is 40 lowercase hex digits.
  constexpr size_t token = 43, id = 40;
  return url.size() == token + 1 + id + 4 && url[token] == '/' &&
         url.substr(token + 1 + id) == ".jpg" &&
         url.substr(0, token).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
             url.npos && url.substr(token + 1, id).find_first_not_of("0123456789abcdef") == url.npos;
}

// RFC 3261 sections 7.3.1 and 20.9. A separate Call-Info may request auto-answer.
// Only a single unambiguous icon is usable. Malformed metadata never rejects a call.
inline std::string_view sip_caller_image(std::string_view message, std::string_view registrar) {
  std::string_view icon;
  sip_record_fields(message, "Call-Info", [&](std::string_view field) {
    while (!field.empty()) {
      const auto item = sip_record_first_list_value(field);
      field.remove_prefix(item.size() + (item.size() < field.size()));
      auto value = sip_record_trim(item);
      const auto close = value.find('>');
      if (value.empty() || value.front() != '<' || close == value.npos) continue;
      auto parameter = sip_record_trim(value.substr(close + 1));
      if (parameter.empty() || parameter.front() != ';') continue;
      parameter.remove_prefix(1);
      const auto eq = parameter.find('=');
      if (eq == parameter.npos || !sip_header_name_equal(sip_record_trim(parameter.substr(0, eq)), "purpose") ||
          !sip_header_name_equal(sip_record_trim(parameter.substr(eq + 1)), "icon")) continue;
      const auto candidate = value.substr(1, close - 1);
      if (!icon.empty() || !sip_caller_image_url(candidate, registrar)) {
        icon = {};
        return false;
      }
      icon = candidate;
    }
    return true;
  });
  return icon;
}

}  // namespace esphome::voip_stack
#endif
