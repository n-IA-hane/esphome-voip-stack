// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#include "ldap_protocol.h"

namespace esphome::ldap_directory {
struct DirectoryContact {
  std::string id, name, user, host, kind, uri, number;
  uint16_t port{5060};
  bool tcp{false};
};
bool map_contact(const Entry &entry, const std::string &default_host, uint16_t default_port,
                 bool default_tcp, DirectoryContact *contact, bool managed_by_ha = false);

#ifdef USE_ESPHOME_VOIP_CONTACT_PHOTO
inline constexpr size_t CONTACT_PHOTO_URL_BYTES = 512;
inline constexpr size_t CONTACT_CATEGORIES_BYTES = 256;
inline constexpr size_t CONTACT_OTHER_NUMBERS_BYTES = 256;
// Optional display media: the first http(s) labeledURI value labelled exactly
// "photo" (RFC 2079), and businessCategory values joined by '\n'. Invalid or
// oversized values are skipped whole; they never invalidate the contact.
// Each non-null output is always assigned, empty when absent.
void map_contact_media(const Entry &entry, std::string *photo_url, std::string *categories,
                       std::string *other_numbers = nullptr);
#endif
}
