// From https://github.com/n-IA-hane/esphome-voip-stack
// If my work has helped you, please consider a donation.
// Your support helps me maintain this project and build new ones.
// https://github.com/sponsors/n-IA-hane

#pragma once

#ifdef USE_ESP32

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "esphome/core/helpers.h"
#include "sip_types.h"

namespace esphome {
namespace voip_stack {

class RtpJitterBuffer {
 public:
  enum class ReadResult : uint8_t {
    FRAME,
    BUFFERING,
    MISSING,
  };

  struct Frame {
    const uint8_t *pcm{nullptr};
    size_t bytes{0};
    uint16_t sequence{0};
    uint32_t timestamp{0};
    bool has_metadata{false};
    bool source_changed{false};
    uint32_t format_packed{0};
  };

  struct Counters {
    uint32_t depth{0};
    uint32_t drops{0};  // Overflow/invalid-frame events, not the number of discarded frames.
    uint32_t discarded_frames{0};
    uint32_t late{0};
    uint32_t missing{0};
    uint32_t duplicates{0};
  };

  RtpJitterBuffer(uint8_t *storage, size_t frame_capacity, uint8_t slots, uint8_t prebuffer);

  void reset();
  struct PushResult {
    uint32_t drops{0};
#ifdef USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG
    Counters on_drop{};
#endif
  };
  bool push(const Frame &frame, std::atomic<uint32_t> *depth = nullptr, PushResult *result = nullptr);
  ReadResult read(uint8_t *out, size_t capacity, uint16_t *sequence = nullptr,
                  uint32_t *timestamp = nullptr, bool *has_metadata = nullptr,
                  size_t *actual_bytes = nullptr,
                  bool *source_changed = nullptr, uint32_t *format_packed = nullptr);
  // To exchange, out supplies an exclusive writable block of exactly frame_capacity_ bytes,
  // outside the current slot pool. Keep the returned pointer across reads and
  // resets until the consumer task ends; never restore its original base.
  // FRAME may exchange the block with a slot. BUFFERING/MISSING leave it intact.
  // Only the consumer pointer moves; allocation bases stay fixed for cleanup.
  // Other capacities or unaligned blocks retain read()'s copy/result contract.
  ReadResult read_exchange(uint8_t *&out, size_t capacity, uint16_t *sequence = nullptr,
                  uint32_t *timestamp = nullptr, bool *has_metadata = nullptr,
                  size_t *actual_bytes = nullptr,
                  bool *source_changed = nullptr, uint32_t *format_packed = nullptr,
                  std::atomic<uint32_t> *depth = nullptr);
  // Check bases and stride against the original allocator's word alignment.
  // This does not verify exclusive ownership or membership in the slot pool.
  bool has_exchange_alignment(const uint8_t *out) const {
    constexpr size_t alignment = alignof(uint32_t);
    return out != nullptr && this->storage_ != nullptr &&
           ((reinterpret_cast<uintptr_t>(out) | reinterpret_cast<uintptr_t>(this->storage_) |
             this->frame_capacity_) & (alignment - 1U)) == 0;
  }
  Counters counters() const;
  uint32_t depth() const;

 protected:
  struct Slot {
    bool valid{false};
    bool has_metadata{false};
    bool source_changed{false};
    uint32_t format_packed{0};
    uint16_t sequence{0};
    uint32_t timestamp{0};
    size_t bytes{0};
    uint8_t *pcm{nullptr};
  };

  static int16_t sequence_delta_(uint16_t sequence, uint16_t reference) {
    return static_cast<int16_t>(sequence - reference);
  }
  bool push_locked_(const Frame &frame);
  ReadResult read_locked_(uint8_t *out, size_t capacity, uint16_t *sequence,
                   uint32_t *timestamp, bool *has_metadata, size_t *actual_bytes,
                   bool *source_changed, uint32_t *format_packed, uint8_t **exchange);
  void clear_slots_();
  void keep_window_from_(uint16_t next_sequence);

  uint8_t *storage_{nullptr};
  size_t frame_capacity_{0};
  uint8_t slot_count_{0};
  uint8_t prebuffer_{0};
  static constexpr uint8_t MAX_SLOTS = 16;
  Slot slots_[MAX_SLOTS]{};
  mutable Mutex mutex_;
  uint32_t valid_count_{0};
  bool buffering_{true};
  bool next_sequence_valid_{false};
  uint16_t next_sequence_{0};
  uint32_t next_audio_timestamp_{0}, audio_timestamp_step_{0};
  Counters counters_{};
};

inline RtpJitterBuffer::RtpJitterBuffer(uint8_t *storage, size_t frame_capacity, uint8_t slots, uint8_t prebuffer)
    : storage_(storage), frame_capacity_(frame_capacity),
      slot_count_(slots > MAX_SLOTS ? MAX_SLOTS : slots), prebuffer_(prebuffer) {
  if (this->storage_ == nullptr || this->frame_capacity_ == 0 || this->slot_count_ == 0) {
    return;
  }
  if (this->prebuffer_ == 0)
    this->prebuffer_ = 1;
  if (this->prebuffer_ > this->slot_count_)
    this->prebuffer_ = this->slot_count_;
  for (uint8_t i = 0; i < this->slot_count_; i++) {
    this->slots_[i].pcm = this->storage_ + (static_cast<size_t>(i) * this->frame_capacity_);
  }
}

inline void RtpJitterBuffer::clear_slots_() {
  for (uint8_t i = 0; i < this->slot_count_; i++) {
    this->slots_[i].valid = false;
    this->slots_[i].bytes = 0;
  }
}

inline void RtpJitterBuffer::keep_window_from_(uint16_t next_sequence) {
  uint32_t count = 0;
  for (uint8_t i = 0; i < this->slot_count_; i++) {
    Slot &slot = this->slots_[i];
    if (!slot.valid)
      continue;
    const int16_t delta = sequence_delta_(slot.sequence, next_sequence);
    if (delta < 0 || delta >= static_cast<int16_t>(this->slot_count_)) {
      this->counters_.discarded_frames++;
      slot.valid = false;
      slot.bytes = 0;
      continue;
    }
    count++;
  }
  this->valid_count_ = count;
}

inline void RtpJitterBuffer::reset() {
  LockGuard lock(this->mutex_);
  this->clear_slots_();
  this->valid_count_ = 0;
  this->buffering_ = true;
  this->next_sequence_valid_ = false;
  this->next_sequence_ = 0;
  this->next_audio_timestamp_ = this->audio_timestamp_step_ = 0;
  this->counters_ = {};
}

inline bool RtpJitterBuffer::push(const Frame &frame, std::atomic<uint32_t> *depth, PushResult *result) {
  if (result != nullptr) result->drops = 0;
  if (this->slot_count_ == 0 || frame.pcm == nullptr || frame.bytes == 0 || frame.bytes > this->frame_capacity_) {
    return false;
  }

  LockGuard lock(this->mutex_);
  const uint32_t before = this->counters_.drops;
  const bool accepted = this->push_locked_(frame);
  // Publish before unlocking so a concurrent consumer cannot publish an older depth last.
  if (depth != nullptr) depth->store(this->valid_count_, std::memory_order_relaxed);
  if (result != nullptr) {
    result->drops = this->counters_.drops - before;
#ifdef USE_ESPHOME_VOIP_STACK_AUDIO_DEBUG
    if (result->drops != 0) {
      result->on_drop = this->counters_;
      result->on_drop.depth = this->valid_count_;
    }
#endif
  }
  return accepted;
}

inline bool RtpJitterBuffer::push_locked_(const Frame &frame) {
  uint16_t sequence = frame.sequence;
  if (!frame.has_metadata) {
    sequence = this->next_sequence_valid_ ? static_cast<uint16_t>(this->next_sequence_ + this->valid_count_) : 0;
  }

  if (!this->next_sequence_valid_) {
    this->next_sequence_ = sequence;
    this->next_sequence_valid_ = true;
  }

  const int16_t delta = sequence_delta_(sequence, this->next_sequence_);
  bool realigned = false;
  if (delta < 0) {
    // Before playout starts, the first datagram is only an anchor. Accept an
    // earlier packet that still fits in the fixed window and move the anchor
    // back so initial network reordering cannot count stale slots toward the
    // prebuffer. Once playout has started, older packets are genuinely late.
    if (this->buffering_ && delta > -static_cast<int16_t>(this->slot_count_)) {
      this->next_sequence_ = sequence;
      this->keep_window_from_(this->next_sequence_);
    } else {
      this->counters_.late++;
      return false;
    }
  } else if (delta >= static_cast<int16_t>(this->slot_count_)) {
    const uint8_t keep_frames = this->slot_count_ > this->prebuffer_ ? this->slot_count_ - this->prebuffer_ : 1;
    this->next_sequence_ = static_cast<uint16_t>(sequence - keep_frames + 1);
    this->keep_window_from_(this->next_sequence_);
    realigned = true;
    this->audio_timestamp_step_ = 0;
    this->counters_.drops++;
  }

  Slot &slot = this->slots_[sequence % this->slot_count_];
  if (slot.valid) {
    if (slot.sequence == sequence) {
      this->counters_.duplicates++;
      return false;
    }
    slot.valid = false;
    slot.bytes = 0;
    if (this->valid_count_ > 0) this->valid_count_--;
    this->counters_.drops++;
    this->counters_.discarded_frames++;
  }

  memcpy(slot.pcm, frame.pcm, frame.bytes);
  slot.valid = true;
  slot.has_metadata = frame.has_metadata;
  slot.source_changed = frame.source_changed;
  slot.format_packed = frame.format_packed;
  slot.sequence = sequence;
  slot.timestamp = frame.timestamp;
  slot.bytes = frame.bytes;
  this->valid_count_++;

  if (realigned) {
    // Anchor playout at the first frame that actually survived the window
    // move. Keeping the purely mathematical window start would manufacture
    // silence when a large sequence jump arrives after a sparse queue.
    for (uint8_t offset = 0; offset < this->slot_count_; offset++) {
      const uint16_t candidate = static_cast<uint16_t>(this->next_sequence_ + offset);
      const Slot &candidate_slot = this->slots_[candidate % this->slot_count_];
      if (candidate_slot.valid && candidate_slot.sequence == candidate) {
        this->next_sequence_ = candidate;
        break;
      }
    }
    this->buffering_ = this->valid_count_ < this->prebuffer_;
  } else if (this->buffering_ && this->valid_count_ >= this->prebuffer_) {
    this->buffering_ = false;
  }
  return true;
}

inline RtpJitterBuffer::ReadResult RtpJitterBuffer::read(uint8_t *out, size_t capacity, uint16_t *sequence,
                                                         uint32_t *timestamp, bool *has_metadata,
                                                         size_t *actual_bytes,
                                                         bool *source_changed, uint32_t *format_packed) {
  LockGuard lock(this->mutex_);
  return this->read_locked_(out, capacity, sequence, timestamp, has_metadata, actual_bytes,
                            source_changed, format_packed, nullptr);
}

inline RtpJitterBuffer::ReadResult RtpJitterBuffer::read_exchange(uint8_t *&out, size_t capacity, uint16_t *sequence,
                                                         uint32_t *timestamp, bool *has_metadata,
                                                         size_t *actual_bytes,
                                                         bool *source_changed, uint32_t *format_packed,
                                                         std::atomic<uint32_t> *depth) {
  uint8_t **exchange = capacity == this->frame_capacity_ && this->has_exchange_alignment(out) ? &out : nullptr;
  LockGuard lock(this->mutex_);
  const auto result = this->read_locked_(out, capacity, sequence, timestamp, has_metadata, actual_bytes,
                                        source_changed, format_packed, exchange);
  if (depth != nullptr) depth->store(this->valid_count_, std::memory_order_relaxed);
  return result;
}

inline RtpJitterBuffer::ReadResult RtpJitterBuffer::read_locked_(uint8_t *out, size_t capacity, uint16_t *sequence,
                                                         uint32_t *timestamp, bool *has_metadata,
                                                         size_t *actual_bytes,
                                                         bool *source_changed, uint32_t *format_packed, uint8_t **exchange) {
  if (this->slot_count_ == 0 || out == nullptr || capacity == 0 || capacity > this->frame_capacity_) {
    return ReadResult::BUFFERING;
  }

  if (!this->next_sequence_valid_ || this->buffering_) {
    if (this->next_sequence_valid_ && this->valid_count_ >= this->prebuffer_) {
      this->buffering_ = false;
    } else {
      return ReadResult::BUFFERING;
    }
  }

  const Slot &expected = this->slots_[this->next_sequence_ % this->slot_count_];
  if ((!expected.valid || expected.sequence != this->next_sequence_) && this->audio_timestamp_step_ != 0) {
    // RTP sequence numbers also count telephone events. Only the nearest
    // future audio frame can prove that sample time has no missing audio.
    for (uint8_t offset = 1; offset < this->slot_count_; ++offset) {
      const uint16_t sequence = static_cast<uint16_t>(this->next_sequence_ + offset);
      const Slot &future = this->slots_[sequence % this->slot_count_];
      if (!future.valid || future.sequence != sequence) continue;
      if (future.has_metadata && !future.source_changed && future.format_packed != 0 &&
          unpack_audio_format(future.format_packed).is_valid() && future.timestamp == this->next_audio_timestamp_)
        this->next_sequence_ = sequence;
      break;
    }
  }

  Slot &slot = this->slots_[this->next_sequence_ % this->slot_count_];
  if (slot.valid && slot.sequence == this->next_sequence_) {
    if (slot.bytes > capacity || (actual_bytes == nullptr && slot.bytes != capacity)) {
      slot.valid = false;
      slot.bytes = 0;
      if (this->valid_count_ > 0) this->valid_count_--;
      this->next_sequence_ = static_cast<uint16_t>(this->next_sequence_ + 1);
      this->next_audio_timestamp_ += this->audio_timestamp_step_;
      this->counters_.drops++;
      this->counters_.discarded_frames++;
      return ReadResult::MISSING;
    }
    if (sequence != nullptr) *sequence = slot.sequence;
    if (timestamp != nullptr) *timestamp = slot.timestamp;
    if (has_metadata != nullptr)
      *has_metadata = slot.has_metadata;
    if (actual_bytes != nullptr) *actual_bytes = slot.bytes;
    if (source_changed != nullptr) *source_changed = slot.source_changed;
    if (format_packed != nullptr) *format_packed = slot.format_packed;
    this->audio_timestamp_step_ = 0;
    if (slot.has_metadata && slot.format_packed != 0) {
      const AudioFormat format = unpack_audio_format(slot.format_packed);
      if (format.is_valid())
        this->audio_timestamp_step_ = audio_format_rtp_clock_rate(format) * format.frame_ms / 1000U;
    }
    this->next_audio_timestamp_ = slot.timestamp + this->audio_timestamp_step_;
    if (exchange != nullptr) {
      uint8_t *old_slot = slot.pcm;
      slot.pcm = out;
      *exchange = old_slot;
    } else {
      memcpy(out, slot.pcm, slot.bytes);
    }
    slot.valid = false;
    slot.bytes = 0;
    if (this->valid_count_ > 0) this->valid_count_--;
    this->next_sequence_ = static_cast<uint16_t>(this->next_sequence_ + 1);
    return ReadResult::FRAME;
  }

  if (this->valid_count_ == 0) {
    // Downstream audio remains buffered between network arrivals. Preserve
    // the established sequence so its next packet can play immediately;
    // restarting prefetch here manufactures periodic silence at 20 ms ptime.
    // Explicit reset and discontinuity realignment still own startup prefetch.
    return ReadResult::BUFFERING;
  }

  this->counters_.missing++;
  this->next_sequence_ = static_cast<uint16_t>(this->next_sequence_ + 1);
  this->next_audio_timestamp_ += this->audio_timestamp_step_;
  return ReadResult::MISSING;
}

inline RtpJitterBuffer::Counters RtpJitterBuffer::counters() const {
  LockGuard lock(this->mutex_);
  Counters out = this->counters_;
  out.depth = this->valid_count_;
  return out;
}

inline uint32_t RtpJitterBuffer::depth() const {
  LockGuard lock(this->mutex_);
  return this->valid_count_;
}

}  // namespace voip_stack
}  // namespace esphome

#endif  // USE_ESP32
