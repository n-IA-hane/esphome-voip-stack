// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#include "sip_types.h"
#include <algorithm>

namespace esphome {
namespace voip_stack {

enum class ProgressTone : uint8_t { NONE, RINGBACK, BUSY, CONGESTION };
enum class ToneCountry : uint8_t { PLAN_ITU, PLAN_IT, PLAN_CH, PLAN_AT, PLAN_DE, PLAN_PT, PLAN_FR, PLAN_NL, PLAN_CZ,
                                   PLAN_BR, PLAN_ES, PLAN_SA, PLAN_US, PLAN_CA, PLAN_GB, PLAN_AU };

struct TonePattern {
  uint16_t hz, second_hz, on_ms, off_ms, next_on_ms = 0, next_off_ms = 0;

  uint16_t terminal_ms() const { return on_ms + off_ms + (next_on_ms ? next_on_ms : on_ms); }
};

// ITU Operational Bulletin 955. Durations alternate sound and silence.
// Both frequencies in a dual-frequency indication are played together.
inline TonePattern progress_pattern(ToneCountry country, ProgressTone tone) {
  const bool ring = tone == ProgressTone::RINGBACK;
  const bool busy = tone == ProgressTone::BUSY;
  if (country == ToneCountry::PLAN_US || country == ToneCountry::PLAN_CA) {
    if (ring) return {440, 480, 2000, 4000};
    return busy ? TonePattern{480, 620, 500, 500} : TonePattern{480, 620, 250, 250};
  }
  if (country == ToneCountry::PLAN_GB || country == ToneCountry::PLAN_AU) {
    if (ring) return {400, 450, 400, 200, 400, 2000};
    if (country == ToneCountry::PLAN_AU) return {425, 0, 375, 375};
    return busy ? TonePattern{400, 0, 375, 375} : TonePattern{400, 0, 400, 350, 225, 525};
  }
  struct Plan { uint16_t hz, on, off, busy, congestion; };
  Plan plan{425, 1000, 4000, 500, 200};
  switch (country) {
    case ToneCountry::PLAN_AT: plan = {420, 1000, 5000, 400, 200}; break;
    case ToneCountry::PLAN_DE: plan = {425, 1000, 4000, 480, 240}; break;
    case ToneCountry::PLAN_PT: plan = {425, 1000, 5000, 500, 200}; break;
    case ToneCountry::PLAN_FR: plan = {440, 1500, 3500, 500, 250}; break;
    case ToneCountry::PLAN_NL:
    case ToneCountry::PLAN_ES: plan.congestion = 250; break;
    case ToneCountry::PLAN_CZ: plan.busy = 330; plan.congestion = 165; break;
    case ToneCountry::PLAN_BR: plan.busy = 250; plan.congestion = 125; break;
    case ToneCountry::PLAN_SA: plan = {425, 1200, 4600, 500, 250}; break;
    default: break;
  }
  const uint16_t pulse = busy ? plan.busy : plan.congestion;
  return {plan.hz, 0, ring ? plan.on : pulse, ring ? plan.off : pulse};
}

inline ProgressTone final_progress_tone(uint16_t code) {
  if (code == 486 || code == 600) return ProgressTone::BUSY;
  return code == 503 ? ProgressTone::CONGESTION : ProgressTone::NONE;
}

// Owned exclusively by the RX task. Write into the existing, zeroed preroll
// buffer. A 5 ms envelope avoids clicks and dual tones share the same 8% peak.
class ProgressOscillator {
 public:
  void render(uint8_t *out, const AudioFormat &fmt, uint32_t revision, ToneCountry country, ProgressTone tone) {
    if (tone == ProgressTone::NONE || !fmt.is_valid()) return;
    if (revision != revision_ || tone != tone_ || rate_ != fmt.sample_rate) {
      revision_ = revision;
      rate_ = fmt.sample_rate;
      tone_ = tone;
      const auto p = progress_pattern(country, tone);
      step_ = (uint64_t(p.hz) << 32) / rate_;
      second_step_ = (uint64_t(p.second_hz) << 32) / rate_;
      first_end_ = p.on_ms * rate_ / 1000;
      second_start_ = (p.on_ms + p.off_ms) * rate_ / 1000;
      second_end_ = p.terminal_ms() * rate_ / 1000;
      cycle_ = p.next_on_ms ? second_end_ + p.next_off_ms * rate_ / 1000 : second_start_;
      position_ = 0;
    }
    const size_t width = fmt.container_bytes_per_sample();
    const int32_t scale = width == 2 ? 1 : (fmt.pcm_format == PcmFormat::S32LE ? 65536 : 256);
    const uint32_t fade = rate_ / 200;
    const size_t count = fmt.nominal_frame_samples();
    for (size_t i = 0; i < count; ++i) {
      if (tone != ProgressTone::RINGBACK && position_ >= second_end_) break;
      const uint32_t pos = position_++;
      if (tone == ProgressTone::RINGBACK && position_ >= cycle_) position_ = 0;
      if (pos >= first_end_ && (pos < second_start_ || pos >= second_end_)) continue;
      const bool second = pos >= second_start_;
      const uint32_t n = second ? pos - second_start_ : pos;
      const uint32_t remaining = (second ? second_end_ : first_end_) - pos - 1;
      int32_t value = wave_(step_ * n);
      if (second_step_) value = (value + wave_(second_step_ * n)) / 2;
      value = value * static_cast<int32_t>(std::min({n, remaining, fade})) / static_cast<int32_t>(fade);
      value *= scale;
      for (uint8_t channel = 0; channel < fmt.channels; ++channel)
        memcpy(out + (i * fmt.channels + channel) * width, &value, width);
    }
  }

 private:
  static int32_t wave_(uint32_t phase) {
    static constexpr int16_t QUARTER[] = {
        0, 64, 129, 193, 257, 321, 385, 448, 511, 574,
        637, 699, 761, 822, 883, 943, 1003, 1062, 1121, 1178,
        1236, 1292, 1347, 1402, 1456, 1509, 1561, 1613, 1663, 1712,
        1760, 1807, 1853, 1898, 1942, 1985, 2026, 2066, 2105, 2143,
        2179, 2214, 2248, 2280, 2312, 2341, 2369, 2396, 2421, 2445,
        2468, 2489, 2508, 2526, 2542, 2557, 2571, 2582, 2593, 2601,
        2608, 2614, 2618, 2620, 2621,
    };
    const uint32_t index = (phase >> 24) & 63U;
    const int32_t sample = QUARTER[(phase & 0x40000000U) ? 64U - index : index];
    return (phase & 0x80000000U) ? -sample : sample;
  }
  ProgressTone tone_{ProgressTone::NONE};
  uint32_t revision_{0}, rate_{0}, position_{0}, step_{0}, second_step_{0};
  uint32_t first_end_{0}, second_start_{0}, second_end_{0}, cycle_{0};
};

}  // namespace voip_stack
}  // namespace esphome
