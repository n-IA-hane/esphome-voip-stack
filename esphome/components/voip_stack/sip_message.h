// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#include "esphome/core/defines.h"

#if defined(USE_ESP32) && defined(USE_ESPHOME_VOIP_SIP_TRANSPORT)

#include "sip_uri_user.h"
#include "sip_sdp_fields.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace esphome {
namespace voip_stack {

static constexpr uint32_t SIP_T1_MS = 500;
static constexpr uint32_t SIP_T2_MS = 4000;
static constexpr uint32_t SIP_TRANSACTION_TIMEOUT_MS = 64 * SIP_T1_MS;

static constexpr size_t MAX_SIP_BODY_BYTES = 4096;
static constexpr size_t MAX_SIP_TCP_RX_BUFFER = 8192;

std::string sip_uri_user_decode(const std::string &raw);
std::string sip_prefix_target_user(std::string_view target, std::string_view prefix);
std::string sip_target_uri(const std::string &target, const std::string &fallback_authority);
std::string sip_normalize_dial_target(const std::string &target, size_t max_bytes);
std::string header_value(const std::string &message, const char *name);
std::string header_values(const std::string &message, const char *name);
bool sip_accepts_sdp(const std::string &message);
bool time_reached(uint32_t now, uint32_t deadline);
std::string message_body(const std::string &message);
bool sip_content_length(const std::string &message, size_t *out);
std::string sip_header_token(
    const std::string &raw,
    size_t max_bytes = VOIP_STACK_MAX_REASON_LEN);
std::string sip_route_id(const std::string &raw, size_t max_bytes);
std::string sip_quoted(const std::string &raw);
std::string sip_name_addr(const std::string &uri,
                          const std::string &display_name = "");
std::string sip_display_name_from_header(const std::string &value,
                                         size_t max_bytes);
bool sip_option_supported(const std::string &message,
                          const char *option);
std::string sip_request_uri(const std::string &message);
std::string reason_text_from_header(const std::string &value);
std::string cseq_method(const std::string &cseq);
uint32_t cseq_number(const std::string &cseq);
std::string via_branch(const std::string &via);
bool sip_method_known_(const std::string &method);
std::string sip_failure_reason_(int status);
std::string tag_from_header(const std::string &value);
std::string name_addr_uri(const std::string &value);
std::string strip_angle_uri(const std::string &value);
bool sip_uri_ipv4_target(const std::string &value, uint32_t *ip_v4,
                         uint16_t *port);
std::string sip_user_from_header(const std::string &value);
std::string response_via_with_rport(const std::string &via,
                                    uint32_t source_ip,
                                    uint16_t source_port);
std::string make_token(const char *prefix);
size_t pcm_to_rtp_payload(const uint8_t *pcm, size_t bytes,
                          const AudioFormat &format, uint8_t *dst,
                          size_t dst_cap);
size_t rtp_payload_to_pcm(const uint8_t *payload, size_t payload_len,
                          const AudioFormat &format, uint8_t *pcm,
                          size_t pcm_cap);

}  // namespace voip_stack
}  // namespace esphome

#endif
