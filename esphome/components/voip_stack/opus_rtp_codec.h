// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#include "esphome/core/defines.h"
#include "sip_types.h"
#include "opus_receive_constraints.h"

#ifdef USE_ESPHOME_VOIP_STACK_OPUS

#include <cstddef>
#include <cstdint>

#include "opus.h"

namespace esphome {
namespace voip_stack {

class OpusRtpCodec {
 public:
  ~OpusRtpCodec();

  bool configure(const AudioFormat *tx, const AudioFormat *rx,
                 size_t max_payload_bytes);
  bool ready_for(const AudioFormat &tx, const AudioFormat &rx) const;
  size_t encode(const uint8_t *pcm, size_t pcm_bytes, const AudioFormat &format,
                uint8_t *payload, size_t payload_capacity,
                const OpusReceiveConstraints &constraints = {});
  size_t decode(const uint8_t *payload, size_t payload_bytes,
                const AudioFormat &format, uint8_t *pcm,
                size_t pcm_capacity);
  void reset();
  void reset_decoder();

 private:
  void clear_();
  bool apply_receive_constraints_(const OpusReceiveConstraints &constraints);

  OpusEncoder *encoder_{nullptr};
  OpusDecoder *decoder_{nullptr};
  AudioFormat tx_format_{};
  AudioFormat rx_format_{};
  size_t max_payload_bytes_{0};
  OpusReceiveConstraints applied_constraints_{};
  bool constraints_applied_{false};
};

}  // namespace voip_stack
}  // namespace esphome

#endif
