// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#ifdef USE_ESP32
#include "esphome/core/defines.h"
#endif

#ifdef USE_ESPHOME_VOIP_DISTINCTIVE_RINGTONES
#include "sip_record.h"
#include <cctype>

namespace esphome::voip_stack {

struct SipRingtone {
  const char *key;
  const char *url;
};

struct SipRingtoneTable {
  const SipRingtone *entries{nullptr};
  size_t count{0};

  // The URI is only a marker. A successful lookup returns a flash string
  // from the firmware's audio_file registry, never text from the request.
  const char *select(std::string_view message) const {
    std::string_view field;
    unsigned fields = 0;
    sip_record_fields(message, "Alert-Info", [&](std::string_view value) {
      field = value;
      return ++fields == 1;
    });
    if (fields != 1 || !sip_record_first(message, "Answer-Mode").empty()) return nullptr;
    const auto trim = [](std::string_view part) {
      const auto first = part.find_first_not_of(" \t\r\n");
      return first == part.npos ? std::string_view{} :
             part.substr(first, part.find_last_not_of(" \t\r\n") - first + 1);
    };
    const auto matches = [](std::string_view value, std::string_view lowercase) {
      if (value.size() != lowercase.size()) return false;
      for (size_t i = 0; i < value.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(value[i])) != lowercase[i]) return false;
      return true;
    };
    const auto separator = field.find(';');
    if (separator == field.npos || !matches(trim(field.substr(0, separator)), "<http://127.0.0.1>"))
      return nullptr;
    field.remove_prefix(separator + 1);
    const auto equals = field.find('=');
    if (equals == field.npos || !matches(trim(field.substr(0, equals)), "info")) return nullptr;
    const auto key = trim(field.substr(equals + 1));
    if (key.empty() || key.size() > 32) return nullptr;
    for (size_t i = 0; i < this->count; ++i)
      if (matches(key, this->entries[i].key)) return this->entries[i].url;
    return nullptr;
  }
};

}  // namespace esphome::voip_stack
#endif
