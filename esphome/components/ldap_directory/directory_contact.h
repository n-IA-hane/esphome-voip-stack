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
}
