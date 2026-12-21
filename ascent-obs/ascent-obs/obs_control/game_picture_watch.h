#pragma once

#include <cstddef>
#include <cstdint>

namespace obs_control {

// Count RGB, ignoring alpha and row padding. Width is in pixels, not bytes.
// Stop as soon as the caller has enough evidence of a picture.
inline uint32_t ColoredPixels(const uint8_t* data, uint32_t width,
                              uint32_t height, uint32_t pitch, uint32_t limit) {
  uint32_t count = 0;
  for (uint32_t y = 0; y < height; ++y) {
    const auto* pixel = data + static_cast<size_t>(pitch) * y;
    for (uint32_t x = 0; x < width; ++x, pixel += 4) {
      if ((pixel[0] | pixel[1] | pixel[2]) && ++count == limit)
        return count;
    }
  }
  return count;
}

// Graphics-thread state. A transient colored splash must not retire the
// monitor. Only consecutive, completely black foreground samples count.
// A hook or source-change notification is never evidence of a picture.
class GamePictureWatch {
 public:
  enum class Action { Continue, TryCompatibility, Lost, Warn };

  bool Due(uint64_t now) {
    if (reported_ || now < next_ms_)
      return false;
    next_ms_ = now + 3000;
    return true;
  }

  void Interrupt() { consecutive_ = 0; }

  Action Observe(uint64_t now, bool black, bool shared_memory,
                 bool window = false) {
    if (reported_)
      return Action::Continue;
    if (!black) {
      // A brief startup splash can precede a broken capture. Once the
      // recording contains sustained color, protect it from a pass restart.
      if (colored_samples_ < 4)
        ++colored_samples_;
      Interrupt();
      return Action::Continue;
    }
    // A stalled renderer, failed readback or a sleep must not cover the
    // observation window with just two samples.
    if (!consecutive_ || now - last_ms_ > 5000) {
      consecutive_ = 0;
      start_ms_ = now;
    }
    last_ms_ = now;
    ++consecutive_;
    if (consecutive_ < 11 || black_ms() < 30000)
      return Action::Continue;
    const bool warn_only = window || colored_samples_ >= 4;
    if (!warn_only && !retried_ && !shared_memory) {
      retried_ = true;
      retry_ms_ = now;
      return Action::TryCompatibility;
    }
    // Even when the game was already using shared memory at startup,
    // allow another five probes before stepping down to window capture.
    if (consecutive_ < 16 || black_ms() < 45000 ||
        (retried_ && now - retry_ms_ < 15000))
      return Action::Continue;
    reported_ = true;
    return warn_only ? Action::Warn : Action::Lost;
  }

  uint64_t black_ms() const { return last_ms_ - start_ms_; }

 private:
  uint64_t next_ms_ = 0;
  uint64_t start_ms_ = 0;
  uint64_t last_ms_ = 0;
  uint64_t retry_ms_ = 0;
  uint32_t consecutive_ = 0;
  uint32_t colored_samples_ = 0;
  bool retried_ = false;
  bool reported_ = false;
};

}  // namespace obs_control
