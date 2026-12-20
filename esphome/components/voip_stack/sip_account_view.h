// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#include "esphome/core/defines.h"
#ifdef USE_ESPHOME_VOIP_REGISTRATION
#include "sip_registration.h"
#include "sip_uri_user.h"

namespace esphome::voip_stack {

// Owned public fields only. An account can remain bound while renewing.
struct SipAccountSummary {
  char account_id[33]{};
  char username[SIP_NAME_BYTES + 1]{};
  bool registered{false};
  RegistrationState state{RegistrationState::DISABLED};
  uint16_t status_code{0};
  bool selected{false};
};
using SipAccountSummaries = std::array<SipAccountSummary, SipRegistration::CAPACITY>;
// Only a native inventory request needs the registrar names. Keep display
// rows fixed-size and never copy account credentials into an API snapshot.
using SipAccountRegistrars = std::array<std::string, SipRegistration::CAPACITY>;

// Cold-path copy only. Consumers own these strings and must not retain a
// pointer into the SIP account pool, which can be replaced or removed.
struct SipAccountSnapshot {
  SipAccountConfig config;
  uint32_t revision{0};
  bool registered{false};
};

}  // namespace esphome::voip_stack
#endif
