#include <cassert>
#include <cmath>
#include <vector>
using namespace esphome::voip_stack;

int main() {
  for (auto pcm : {PcmFormat::S16LE, PcmFormat::S24LE, PcmFormat::S24LE_IN_S32, PcmFormat::S32LE}) {
    for (unsigned rate : {8000, 12000, 16000, 24000, 32000, 44100, 48000}) {
      AudioFormat format{rate, pcm, 2, 10, AudioCodec::PCM};
      const auto width = format.container_bytes_per_sample();
      ProgressOscillator clock;
      std::vector<uint8_t> frame(format.nominal_frame_bytes());
      unsigned crossings = 0;
      int previous = 0;
      for (int tick = 0; tick <= 500; ++tick) {
        std::fill(frame.begin(), frame.end(), 0);
        clock.render(frame.data(), format, 1, ToneCountry::PLAN_IT, ProgressTone::RINGBACK);
        bool heard = false;
        for (size_t i = 0; i < frame.size(); i += width * 2) {
          assert(!memcmp(&frame[i], &frame[i + width], width));
          const size_t top = pcm == PcmFormat::S16LE ? 1 : pcm == PcmFormat::S32LE ? 3 : 2;
          const int value = static_cast<int8_t>(frame[i + top]) * 256 + frame[i + top - 1];
          assert(std::abs(value) <= 2621);
          if (pcm == PcmFormat::S24LE_IN_S32) assert(frame[i + 3] == (value < 0 ? 255 : 0));
          if (previous <= 0 && value > 0 && tick < 100) ++crossings;
          heard |= value != 0;
          previous = value;
        }
        assert(heard == (tick < 100 || tick == 500));
      }
      assert(crossings == 425);
    }
  }
  AudioFormat format{8000, PcmFormat::S16LE, 1, 10, AudioCodec::PCM};
  for (auto tone : {ProgressTone::RINGBACK, ProgressTone::BUSY, ProgressTone::CONGESTION}) {
    ProgressOscillator clock;
    double a = 0, b = 0;
    for (int tick = 0; tick < 200; ++tick) {
      int16_t out[80]{};
      clock.render(reinterpret_cast<uint8_t *>(out), format, 4, ToneCountry::PLAN_US, tone);
      const int pulse = tone == ProgressTone::BUSY ? 50 : 25;
      const bool heard = std::any_of(out, out + 80, [](int x) { return x != 0; });
      assert(heard == (tone == ProgressTone::RINGBACK || tick < pulse || (tick >= 2 * pulse && tick < 3 * pulse)));
      if (tick >= 20) continue;
      for (int i = 0; i < 80; ++i) {
        const double time = 2 * M_PI * (tick * 80 + i) / 8000;
        a += out[i] * sin(time * 480);
        b += out[i] * sin(time * (tone == ProgressTone::RINGBACK ? 440 : 620));
      }
    }
    assert(a > 900000 && b > 900000);
  }
}
