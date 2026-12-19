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

// The PBX chooses its resource and HTTP(S) port. Only the display knows which
// origins, paths and media types it can fetch.
inline bool sip_caller_image_url(std::string_view url, std::string_view registrar) {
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

  // RFC 3986 path and query syntax. Inspect escapes without changing the URL
  // and reject control bytes, backslashes and parent directory segments.
  constexpr std::string_view punctuation = "-._~!$&'()*+,;=:@/?";
  bool path = true;
  int dots = 0;
  for (size_t i = slash; i < url.size(); ++i) {
    unsigned char ch = url[i];
    if (ch == '%') {
      if (i + 2 >= url.size()) return false;
      const auto hi = sip_hex_value(url[i + 1]), lo = sip_hex_value(url[i + 2]);
      if (hi == 0xff || lo == 0xff) return false;
      ch = static_cast<unsigned char>((hi << 4) | lo);
      if (ch < 32 || ch == 127 || ch == '\\') return false;
      i += 2;
    } else if (ch >= 127 || (!std::isalnum(ch) && punctuation.find(ch) == punctuation.npos)) {
      return false;
    }
    if (!path) continue;
    if (ch == '/' || url[i] == '?') {
      if (dots == 2) return false;
      dots = 0;
      if (url[i] == '?') path = false;
    } else {
      dots = ch == '.' && dots >= 0 ? dots + 1 : -1;
    }
  }
  return dots != 2;
}

// RFC 3261 sections 7.3.1 and 20.9. A separate Call-Info may request auto-answer.
// Only a single unambiguous icon is usable. Malformed metadata never rejects a call.
inline std::string_view sip_caller_image(std::string_view message, std::string_view registrar) {
  std::string_view icon;
  sip_record_fields(message, "Call-Info", [&](std::string_view field) {
    while (!field.empty()) {
      // Commas inside the angle-bracketed URI are data. Only a comma
      // following the URI and its parameters separates two entries.
      const auto open = field.find_first_not_of(" \t\r\n");
      if (open == field.npos || field[open] != '<') break;
      const auto close = field.find('>', open + 1);
      if (close == field.npos) break;
      const auto candidate = field.substr(open + 1, close - open - 1);
      field.remove_prefix(close + 1);
      const auto item = sip_record_first_list_value(field);
      field.remove_prefix(item.size() + (item.size() < field.size()));
      auto parameter = sip_record_trim(item);
      if (parameter.empty() || parameter.front() != ';') continue;
      parameter.remove_prefix(1);
      const auto eq = parameter.find('=');
      if (eq == parameter.npos || !sip_header_name_equal(sip_record_trim(parameter.substr(0, eq)), "purpose") ||
          !sip_header_name_equal(sip_record_trim(parameter.substr(eq + 1)), "icon")) continue;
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
